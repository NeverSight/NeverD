"""Upper-bound experiment for memory-preservation extensions of callx-route.

The native route replay forgets all scratch memory at a store through an
unknown pointer and at a call it passes over. Any sound extension (callee
summaries, escape analysis) can only keep a subset of what is forgotten. This
probe runs the repair engine's fresh-root search with an oracle executor that
forgets nothing: unknown-pointer stores do not clear memory, and a CALLX whose
target the route does not determine is passed over as a normal return with
memory kept. Routes the oracle finds are not evidence (the oracle is
unsound); their count bounds what a preservation extension could add.
Usage: oracle_probe.py <out.json> <programs...>"""
import collections, json, sys, time
from pathlib import Path
import z3

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import repair  # noqa: E402


class Oracle(repair.Exec):
    def write(self, st, addr, value, n):
        if not isinstance(addr, int):
            return                              # oracle: unknown stores clobber nothing
        return super().write(st, addr, value, n)

    def step(self, st, pc):
        op = self.im.ins[pc][0]
        host = self.im.op[op][1] == 'Call' and pc not in self.im.calls
        before = dict(st.mem) if host else None
        r = super().step(st, pc)
        if host and before:
            for a, v in before.items():          # oracle: a host call forgets nothing it did not write
                st.mem.setdefault(a, v)
        if r[0] == 'callx' and r[1] is None:
            # pass over the callback, keeping memory (oracle)
            st.regs[0] = self.fresh('ret')
            for k in range(1, 6):
                st.regs[k] = self.fresh('clob')
            return ('next', pc + 1)
        return r


FRAME = 4096
STACK_LO, STACK_HI = 0x200000000, 0x300000000
# Upper-bound variant: a passed-over callback cannot read r0 or r6-r9.
import os as _os
NO_SAVED_EXPOSURE = _os.environ.get('ESC_NO_SAVED') == '1'
# Mirror the native route replay's frame forgetting on guest entry and return.
NATIVE_FRAMES = _os.environ.get('ESC_NATIVE_FRAMES') == '1'


class EState(repair.State):
    __slots__ = ('prov', 'mprov', 'exposed', 'prov_stack')

    def copy(self):
        c = EState(list(self.regs), dict(self.mem), [list(f) for f in self.frames], self.stack, list(self.path),
                   self.fresh)
        c.prov, c.mprov, c.exposed = list(self.prov), dict(self.mprov), set(self.exposed)
        c.prov_stack = [list(x) for x in self.prov_stack]
        return c


class Escape(repair.Exec):
    """Sound under frame discipline (P3): a pointer derived from a frame by
    arithmetic stays inside that frame. Registers and stack words carry the
    route frames they may point into; a frame is exposed once a pointer into
    it is stored outside it or is in r0-r9 at a call the route passes over.
    A passed-over callback and a store through an unknown pointer without
    frame provenance forget everything except unexposed frames; a store
    through an unknown frame-derived pointer forgets only those frames."""

    def start(self, root):
        b = super().start(root)
        st = EState(b.regs, b.mem, b.frames, b.stack, b.path, b.fresh)
        st.prov_stack = []
        st.prov = [frozenset()] * 11
        st.prov[10] = frozenset([st.regs[10]])
        st.mprov = {}
        st.exposed = set()
        return st

    def frame_of(self, addr):
        return None

    def keep_only(self, st, frames):
        def kept(a):
            return any(f - FRAME <= a < f for f in frames)
        for a in [a for a in st.mem if not kept(a)]:
            del st.mem[a]
        for a in [a for a in st.mprov if not kept(a)]:
            del st.mprov[a]

    def drop_frames(self, st, frames):
        for a in [a for a in st.mem if any(f - FRAME <= a < f for f in frames)]:
            del st.mem[a]
        for a in [a for a in st.mprov if any(f - FRAME <= a < f for f in frames)]:
            del st.mprov[a]

    def live_frames(self, st):
        fs = {st.regs[10]} | {fr[4] for fr in st.frames}
        return {f for f in fs if isinstance(f, int)}

    def write(self, st, addr, value, n):
        if not isinstance(addr, int):
            return                       # handled in step (needs the base provenance)
        return super().write(st, addr, value, n)

    def step(self, st, pc):
        im = self.im
        op, d, s, off, imm = im.ins[pc]
        name, kind, form, w, eff = im.op[op]
        prov = st.prov
        if kind == 'Store':
            base = st.regs[d]
            vprov = frozenset() if form == 'StoreImm' else prov[s]
            if isinstance(base, int):
                a = (base + off) & repair.MASK
                own = [f for f in self.live_frames(st) if f - FRAME <= a < f]
                if vprov and not (own and all(f in own for f in vprov)):
                    st.exposed |= set(vprov)
                if w == 64:
                    if vprov:
                        st.mprov[a] = vprov
                    else:
                        st.mprov.pop(a, None)
                r = super().step(st, pc)
            else:
                if vprov:
                    st.exposed |= set(vprov)
                if prov[d]:
                    self.drop_frames(st, prov[d])
                else:
                    self.keep_only(st, self.live_frames(st) - st.exposed)
                st.path.append(pc)
                r = ('next', pc + 1)
            return r
        if kind == 'Load':
            base = st.regs[s]
            p = frozenset()
            if isinstance(base, int) and w == 64:
                p = st.mprov.get((base + off) & repair.MASK, frozenset())
            r = super().step(st, pc)
            prov[d] = p
            return r
        if kind == 'CallX':
            reg = d if self.v3 else (imm & 0xf)
            t = st.regs[reg]
            if not isinstance(t, int) or im.slot(t) is None:
                for k in (range(1, 6) if NO_SAVED_EXPOSURE else range(0, 10)):
                    st.exposed |= set(prov[k])
                self.keep_only(st, self.live_frames(st) - st.exposed)
                st.path.append(pc)
                st.regs[0] = self.fresh('ret')
                for k in range(1, 6):
                    st.regs[k] = self.fresh('clob')
                    prov[k] = frozenset()
                prov[0] = frozenset()
                return ('next', pc + 1)
        if kind == 'Call' and pc not in im.calls:
            before = dict(st.mem)
            r = super().step(st, pc)
            for k in range(0, 6):
                prov[k] = frozenset()
            return r
        saved = list(prov)
        if kind == 'Exit' and st.frames and NATIVE_FRAMES:
            self.drop_frames(st, [st.regs[10]])    # the native replay forgets the returning frame
        r = super().step(st, pc)
        if kind in ('Call', 'CallX'):
            # descended: the callee sees the argument registers; r10 is its frame
            if NATIVE_FRAMES and isinstance(st.regs[10], int):
                self.drop_frames(st, [st.regs[10]])  # and the entered frame starts unknown
            prov[10] = frozenset([st.regs[10]])
            st.prov_stack = st.prov_stack + [saved[6:11]]
            return r
        if kind == 'Exit':
            if st.prov_stack:
                prov[6:11] = st.prov_stack[-1]
                st.prov_stack = st.prov_stack[:-1]
            for k in range(1, 6):
                prov[k] = frozenset()
            return r
        if op == 0x18 or form in ('BranchImm', 'BranchReg') or kind == 'Jump':
            if op == 0x18:
                prov[d] = frozenset()
            return r
        if kind == 'Mov':
            prov[d] = prov[s] if form == 'DstSrc' and w == 64 else frozenset()
        elif w == 64 and form == 'DstSrc':
            prov[d] = prov[d] | prov[s]
        elif w != 64:
            prov[d] = frozenset()
        prov[10] = frozenset([st.regs[10]])
        return r


def probe(name, oracle, budget):
    E = HERE
    rows = [json.loads(l) for l in open(E / 'final/confirmed.jsonl')]
    sites = [r for r in rows if r['sample'] == name and r['disposition'] == 'relocated_closure_target_bound']
    cert = json.loads((E / 'relocated/out7' / (name + '.json')).read_text())
    released = set(cert['released_slots'])
    ex = {False: repair.Exec, True: Oracle, 'escape': Escape}[oracle](name)
    found = {}
    for r in sorted(sites, key=lambda r: r['slot']):
        b = r['relocated_target_bound']
        bound = set(b['targets']) if b.get('bound') == 'vtable_slot' else released
        got, tries = repair.fresh_site(ex, r['slot'], bound, budget)
        if got:
            found[r['slot']] = got['target']
    return dict(sites=len(sites), found=found)


if __name__ == '__main__':
    out = Path(sys.argv[1])
    res = {}
    budget = dict(steps=12000, seconds=10, length=30000)
    for n in sys.argv[2:]:
        t0 = time.time()
        modes = (sys.argv[1].split('-')[0] == 'escape') and ('escape',) or (False, True)
        got = {m: probe(n, m, budget) for m in modes}
        res[n] = dict(sites=next(iter(got.values()))['sites'],
                      **{str(m): sorted(v['found']) for m, v in got.items()}, seconds=round(time.time() - t0))
        print(n, res[n]['sites'], {str(m): len(v['found']) for m, v in got.items()}, flush=True)
        out.write_text(json.dumps(res, indent=1) + '\n')
