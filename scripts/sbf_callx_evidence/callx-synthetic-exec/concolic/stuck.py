"""Why did a concolic round stop short of the open sites?

For every program, take the run that came closest (static distance) to an
open site and look at the branch where it turned away. Classify the branch:
symbolic (a solvable condition the round did not flip or found unsat) or
concrete, and for a concrete one, where its operands came from (the last
definition of each register: a load from the input region with the field it
reads, a syscall result, a load from elsewhere, or a constant)."""
import collections, json, sys
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import sbfsym  # noqa: E402
import steer  # noqa: E402


def field(layout, addr):
    for i, a in enumerate(layout.accounts):
        if a.get('dup') is not None:
            continue
        s = a['start']
        if s <= addr < s + 88:
            o = addr - s
            return 'account%d.%s' % (i, 'flags' if o < 8 else 'key' if o < 40 else 'owner' if o < 72 else 'lamports' if o < 80 else 'data_len')
        if a['data'] <= addr < a['data'] + a['len']:
            return 'account%d.data' % i
    if layout.ix_start - 8 <= addr < layout.ix_start:
        return 'ix.len'
    if addr >= layout.ix_start:
        return 'ix.data'
    return 'input'


def origin(im, R, t, reg, layout):
    """Walk back from step t to the last instruction that defined reg."""
    for k in range(t - 1, max(-1, t - 5000), -1):
        pc = int(R[k, 11])
        op, d, s, off, imm = im.ins[pc]
        nm, kind, form = im.op[op][:3]
        if kind == 'Call' and pc not in im.calls and reg == 0:
            return 'syscall:' + sbfsym.hosts.get(imm & 0xffffffff, '?')
        if kind in ('Call', 'CallX') and reg == 0:
            return 'return'
        if d != reg or kind in ('Store',) or form in ('BranchImm', 'BranchReg', 'Branch') or kind in ('Jump', 'Exit', 'Call', 'CallX'):
            continue
        if kind == 'Load':
            a = (int(R[k, s]) + off) & sbfsym.MASK
            region = a >> 32
            if region == 4:
                return 'input:' + field(layout, a)
            return {1: 'load:image', 2: 'load:stack', 3: 'load:heap'}.get(region, 'load:other')
        if kind == 'LoadImm':
            return 'const'
        if kind == 'Mov' and form == 'DstImm':
            return 'const'
        if kind == 'Mov' and form == 'DstSrc':
            reg = s
            continue
        return 'alu:' + kind
    return 'unknown'


if __name__ == '__main__':
    out = Path(sys.argv[1])
    report, tally = {}, collections.Counter()
    for res in sorted(out.glob('*/result.json')):
        name = res.parent.name
        s = steer.Search(name, res.parent, 0, 0, 0, 0)
        runs = [(json.loads(Path(f).read_text()), r) for f, r in steer.realized_seeds(name)]
        for regs in sorted((res.parent / 'runs').glob('*/traces/*.regs')):
            if regs.with_suffix('.program_id').read_text().strip() != s.pid:
                continue
            fx = res.parent / 'fixtures' / (regs.parent.parent.name + '.json')
            runs.append((json.loads(fx.read_text()), regs))
        best = None
        for fx, r in runs:
            R = sbfsym.load_trace(r)
            for t, pc in enumerate(R[:, 11].tolist()):
                d = s.dist.get(int(pc))
                if d is not None and (best is None or d < best[0]):
                    best = (d, t, int(pc), fx, r)
        if best is None:
            continue
        d, t, pc, fx, r = best
        R = sbfsym.load_trace(r)
        conc = sbfsym.Concolic(name, fx, R, s.pid, extra=True).run()
        sym_steps = {b[0] for b in conc.branches}
        # The first branch at or after t whose other successor is closer.
        why = None
        for k in range(t, min(len(R) - 1, t + 3000)):
            p = int(R[k, 11])
            op, dd, ss, off, imm = s.im.ins[p]
            if s.im.op[op][2] not in ('BranchImm', 'BranchReg'):
                continue
            nxt = int(R[k + 1, 11])
            other = p + 1 + off if nxt == p + 1 else p + 1
            do, dt = s.dist.get(other), s.dist.get(nxt)
            if do is not None and (dt is None or do < dt):
                srcs = [origin(s.im, R, k, dd, conc.layout)]
                if s.im.op[op][2] == 'BranchReg':
                    srcs.append(origin(s.im, R, k, ss, conc.layout))
                why = dict(step=k, pc=p, other=other, distance=do, symbolic=k in sym_steps, operands=srcs)
                break
        report[name] = dict(closest=d, at=pc, trace=str(r), blocked=why)
        if why:
            tally['symbolic' if why['symbolic'] else 'concrete:' + '+'.join(sorted(set(x.split(':')[0] + (':' + x.split(':')[1].split('.')[-1] if x.startswith('input') else '') for x in why['operands'])))] += 1
        else:
            tally['no_closer_branch'] += 1
    (out / 'stuck.json').write_text(json.dumps(dict(tally=dict(tally), programs=report), indent=1) + '\n')
    print(json.dumps(dict(tally)))
