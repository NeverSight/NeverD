"""Typed io::Error Custom payload dispatch (premise C).

std::io::Error's repr is a tagged pointer (repr & 3: 0 SimpleMessage, 1 Custom, 2 Os, 3 Simple).
A Custom repr points one byte past a 24-byte heap box Custom { error: Box<dyn Error + Send + Sync>
(data @0, vtable @8), kind @16 }, so the payload vtable is the word at repr + 7.

Premise C: a Custom box is built only by std's Repr::new_custom after Box::new(Custom { .. }),
inlined or not: a 24-byte, 8-aligned allocation into which the code stores the kind byte at +16
and the payload vtable at +8 before tagging the pointer with + 1; the box's vtable word is not
written afterwards. Then the payload vtable of every Custom repr is one of the vtables those
constructions store: an LDDW constant, or the vtable argument of a constructor function at each
of its direct calls. A program with no such construction has no Custom repr at all, so its tag-1
dispatches have no target.

Premise C2 (anyhow): an anyhow::Error points at a box whose first word is its ErrorVTable, a
static table of function pointers written when the box is built; dispatch through [[x + 0] + k]
with the object x passed in r1 goes to slot k of such a table (every LDDW-materialized table of
at least four code addresses, with no drop/size/align header).

Per program:
  - constructions: every `add rX, 1` whose rX holds the result of a call with r1 = 24, r2 = 8, on
    a single-predecessor chain that stores a byte at rX + 16 and a word at rX + 8 (calls that
    never return are not predecessors); the stored vtable must resolve, along the same kind of
    chain, to an LDDW constant or to an entry argument of the enclosing function (refused
    otherwise);
  - V: those constants, and for a constructor function (whose code address must not be
    materialized, so it is only called directly) the vtable argument at every direct call, which
    must be an LDDW constant in the calling block (refused otherwise);
  - typed sites: a CALLX whose target register is [[x + 7] + k] (8-byte loads, straight line in
    one block, x not redefined) on a path that has just tested x & 3 against 0 and against the
    tags 2 and 3 (the io::Error tag-1 test);
  - targets of a typed site: the code addresses at slot k of every vtable in V (a null entry is no
    target; the drop sites test it before calling);
  - trace check: at every traced execution of a typed site's vtable load the loaded word is in V,
    and every traced call of a typed site goes to one of its targets.
v2: the tag-1 test may come along several paths (every backward path must establish it).
v3: premise A' for core::fmt::write's argument calls (targets: code addresses stored to frame cells
next to LDDW, or named by data words).
Usage: iotyped-v3.py <program>...  (prints a summary; writes $IOT_OUT/<program>.json)"""
import collections, hashlib, json, os, struct, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import nichedead as nd  # noqa: E402
M = nd.M
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M / 'relocated'))


def lddw_val(im, q):
    return ((im.ins[q + 1][4] & 0xffffffff) << 32) | (im.ins[q][4] & 0xffffffff)


def materialized(p, f):
    im = p.im
    for q in im.starts:
        if im.ins[q][0] == 0x18 and im.slot(lddw_val(im, q)) == f:
            return True
    for lo, hi, immutable, data in im.regions:
        for o in range((8 - lo % 8) % 8, len(data) - 7, 8):
            v = struct.unpack_from('<Q', data, o)[0]
            if im.slot(v) == f and not (im.base <= lo + o < im.base + 8 * len(im.ins)):
                return True
    return False


def reg_def_const(im, c, reg):
    """LDDW constant defining reg before the call at c in its straight-line block, or None."""
    q = c - 1
    while q >= 0 and c - q < 64:
        if q in im.starts:
            op, d, s, off, imm = im.ins[q]
            kind = im.op[op]
            if kind[1] in ('Call', 'CallX', 'Exit') or kind[1] == 'Jump' or kind[2] in ('BranchImm', 'BranchReg'):
                return None
            if q in im.jump_targets if hasattr(im, 'jump_targets') else False:
                return None
            if d == reg and kind[1] != 'Store':
                return lddw_val(im, q) if op == 0x18 else None
        q -= 1
    return None


def typed_sites(p):
    """CALLX pcs with the [[x+7]+k] chain after the io::Error tag-1 test:
    {pc: dict(k, load_pc, vreg, xreg)}."""
    im = p.im
    out = {}
    for c in im.starts:
        op = im.ins[c][0]
        if im.op[op][1] != 'CallX':
            continue
        treg = im.ins[c][4] & 0xf if im.v != 3 else im.ins[c][1]
        # straight-line backwards within the block: rT <- [rV + k], rV <- [rX + 7]
        want, k, lv, vreg, xreg = treg, None, None, None, None
        q = c - 1
        ok = False
        while q >= 0 and c - q < 16:
            if q not in im.starts:
                q -= 1
                continue
            o2, d, s, off, imm = im.ins[q]
            kind = im.op[o2]
            if kind[1] in ('Call', 'CallX', 'Exit'):
                break
            if kind[2] in ('BranchImm', 'BranchReg') or kind[1] == 'Jump':
                # a null test of the target register between its load and the call is allowed
                if not (kind[2] == 'BranchImm' and d == treg and imm == 0 and k is None
                        and kind[1] in ('Eq', 'Ne')):
                    break
                q -= 1
                continue
            if d == want and kind[1] != 'Store':
                if o2 == 0x79 and k is None:
                    k, want, vreg = off, s, s
                elif o2 == 0x79 and k is not None and off == 7:
                    lv, xreg = q, s
                    ok = True
                    break
                else:
                    break
            elif xreg is not None and d == xreg and kind[1] != 'Store':
                break
            q -= 1
        if not ok:
            continue
        # single entry: every instruction after the vtable load up to the call is entered only
        # from the instruction before it (the fall-through of a null test included)
        if any(q2 in im.starts and set(im.pred.get(q2, [])) - {q2 - 1, q2 - 2}
               for q2 in range(lv + 1, c + 1)):
            continue
        # a null test inside must fall through to the call: jeq rT, 0 jumps away, jne rT, 0 must not
        nulls = [q2 for q2 in range(lv + 1, c) if q2 in im.starts and im.op[im.ins[q2][0]][2] == 'BranchImm']
        if any(im.op[im.ins[q2][0]][1] != 'Eq' or q2 + 1 + im.ins[q2][3] <= c for q2 in nulls):
            continue
        # the tag-1 test: walking back from the load over the dominating straight-line code and
        # single-predecessor edges, find t = x & 3 and the tests t != 0 and t not in {2, 3}
        if tag1_tested(p, lv, xreg):
            out[c] = dict(k=k, load_pc=lv, vreg=vreg, xreg=xreg)
    return out


def tag1_tested(p, at, xreg):
    """Is `at` reached only along paths on which x & 3 was tested to be 1 (t == 0 and t in {2, 3}
    both excluded) after x's last definition, with x unchanged since? v2: every backward path (up
    to 64 paths of at most 80 instructions, never-returning calls are not predecessors) must
    establish it; a path that reaches a function entry or the bounds first fails."""
    im = p.im
    paths, todo = [], [(at, [])]
    while todo:
        cur, acc = todo.pop()
        if len(paths) + len(todo) > 64:
            return False
        prs = preds(p, cur)
        if cur == p.owner(cur) or not prs or len(acc) >= 80:
            paths.append(acc)
            continue
        # stop extending once this path already establishes the test
        if acc and _eval_path(p, list(reversed(acc)), xreg):
            paths.append(acc)
            continue
        for q in prs:
            todo.append((q, acc + [(q, cur)]))
    return bool(paths) and all(_eval_path(p, list(reversed(acc)), xreg) for acc in paths)


def _eval_path(p, path, xreg):
    im = p.im
    regs = {xreg: 'x'}
    seen = set()
    for q, nxt in path:
        op, d, s, off, imm = im.ins[q]
        kind = im.op[op]
        k1, k2 = kind[1], kind[2]
        if k2 in ('BranchImm', 'BranchReg'):
            taken = q + 1 + off
            took = (nxt == taken) and nxt != q + 1
            fell = (nxt == q + 1) and nxt != taken
            a = regs.get(d)
            if k2 == 'BranchReg':
                b = regs.get(s)
                if isinstance(a, tuple) and a[0] == 'imm' and a[1] == 2 and b == 'tagm2' and k1 == 'UGt' and fell:
                    seen.add('not23')            # 2 > t - 2 (unsigned) skips t in {2, 3}
                continue
            if a == 'tag' and imm == 0 and ((k1 == 'Eq' and fell) or (k1 == 'Ne' and took)):
                seen.add('not0')
            elif a == 'tagm2' and imm == 2 and k1 == 'ULt' and fell:
                seen.add('not23')
            elif a == 'tag' and imm == 1 and k1 in ('SGt', 'UGt') and fell:
                seen.add('not23')
            elif a == 'tag' and imm == 1 and ((k1 == 'Eq' and took) or (k1 == 'Ne' and fell)):
                seen |= {'not0', 'not23'}
            continue
        if k1 in ('Store', 'Jump', 'Exit'):
            continue
        if k1 in ('Call', 'CallX'):
            for r_ in range(0, 6):
                if regs.get(r_) in ('x', 'tag', 'tagm2'):
                    regs[r_] = None
            continue
        if k1 == 'Mov' and k2 == 'DstSrc':
            regs[d] = regs.get(s)
        elif k1 == 'Mov' and k2 == 'DstImm':
            regs[d] = ('imm', imm)
        elif k1 == 'And' and k2 == 'DstImm' and imm == 3 and regs.get(d) == 'x':
            regs[d] = 'tag'
        elif k1 == 'Add' and k2 == 'DstImm' and imm == -2 and regs.get(d) == 'tag':
            regs[d] = 'tagm2'
        else:
            if d == xreg:
                regs = {d: 'x'}
                seen = set()
                continue
            regs[d] = None
    return regs.get(xreg) == 'x' and seen >= {'not0', 'not23'}

def fnptr_tables(p):
    """Constants an LDDW materializes that point at tables of >= 4 code addresses with a code
    address in the second word too (fn-pointer vtables without a drop/size/align header, such as
    anyhow's ErrorVTable). Premise C2: anyhow's ErrorImpl keeps such a table pointer at +0, written
    only when the box is built."""
    im = p.im
    out = set()
    for q in im.starts:
        if im.ins[q][0] != 0x18:
            continue
        c = lddw_val(im, q)
        n = 0
        while n < 16:
            w = im.ro(c + 8 * n, 8)
            if w is None or im.slot(w) is None:
                break
            n += 1
        if n >= 4:
            out.add(c)
    return out


def thin_sites(p):
    """CALLX pcs whose target is [[x + 0] + k] with x passed in r1 (straight line, one block, x
    not redefined between its vtable load and the call): dispatch through a vtable kept at the
    start of the object itself (anyhow::Error's inner box). {pc: dict(k, load_pc, vreg, xreg)}"""
    im = p.im
    out = {}
    for c in im.starts:
        if im.op[im.ins[c][0]][1] != 'CallX':
            continue
        treg = im.ins[c][4] & 0xf if im.v != 3 else im.ins[c][1]
        want, k, lv, vreg = treg, None, None, None
        q = c - 1
        while q >= 0 and c - q < 12:
            if q not in im.starts:
                q -= 1
                continue
            o2, d, s, off, imm = im.ins[q]
            kind = im.op[o2]
            if kind[1] in ('Call', 'CallX', 'Exit', 'Jump') or kind[2] in ('BranchImm', 'BranchReg'):
                break
            if d == want and kind[1] != 'Store':
                if o2 == 0x79 and k is None:
                    k, want, vreg = off, s, s
                elif o2 == 0x79 and k is not None and off == 0 and s == 1:
                    lv = q
                    break
                else:
                    break
            q -= 1
        if lv is None:
            continue
        if any(q2 in im.starts and set(im.pred.get(q2, [])) - {q2 - 1, q2 - 2} for q2 in range(lv + 1, c + 1)):
            continue
        # r1 (the object) unchanged from the vtable load to the call
        if any(q2 in im.starts and im.ins[q2][1] == 1 and im.op[im.ins[q2][0]][1] not in ('Store',)
               for q2 in range(lv + 1, c)):
            continue
        out[c] = dict(k=k, load_pc=lv, vreg=vreg, xreg=1, premise='C2')
    return out




def preds(p, pc):
    """Predecessors of pc, without the fall-through of a call that never returns (abort,
    sol_panic_, functions that end only in such calls)."""
    im = p.im
    out = []
    for q in im.pred.get(pc, []):
        if q == pc - 1 and q in im.starts and im.op[im.ins[q][0]][1] == 'Call':
            g = im.calls.get(q)
            if (g is not None and g in p.noret) or p.host(q) in (b'abort', b'sol_panic_'):
                continue
        out.append(q)
    return out

def tag_sites(p):
    """Every Custom construction: an `add rX, 1` whose rX holds the result of a 24-byte, 8-aligned
    allocation that this straight-line region stored a byte at +16 and a word at +8 into. Returns
    ({add pc: vtable source}, refused): a source is ('const', c) or ('arg', f, i) (entry argument
    r_i of function f, unchanged on the single-predecessor chain from f's entry)."""
    im = p.im
    out, refused = {}, []
    for q in im.starts:
        op, d, s, off, imm = im.ins[q]
        kind = im.op[op]
        if not (kind[1] in ('Add', 'Or') and kind[2] == 'DstImm' and imm == 1 and kind[3] == 64):
            continue
        X = d
        # walk back over the single-predecessor chain collecting stores through X until the
        # allocation call that defined X (r0 of a call with r1 = 24, r2 = 8, possibly moved)
        chain = []
        cur = q
        for _ in range(40):
            prs = preds(p, cur)
            if len(prs) != 1:
                break
            cur = prs[0]
            chain.append(cur)
        st8 = st16 = None
        alloc = None
        regX = {X}
        for c in chain:
            o2, d2, s2, off2, imm2 = im.ins[c]
            k2 = im.op[o2]
            if k2[1] == 'Store' and d2 in regX:
                if off2 == 8 and k2[3] == 64 and k2[2] == 'StoreReg' and st8 is None:
                    st8 = (c, s2)
                elif off2 == 16 and k2[3] == 8 and st16 is None:
                    st16 = c
                continue
            if k2[1] == 'Mov' and k2[2] == 'DstSrc' and d2 in regX:
                regX = (regX - {d2}) | {s2}
                continue
            if k2[1] == 'Call' and 0 in regX:
                # the allocation: r1 = 24, r2 = 8 set in the straight line before it
                vals = {}
                for c2 in chain[chain.index(c) + 1:chain.index(c) + 12]:
                    o3, d3, s3, off3, imm3 = im.ins[c2]
                    k3 = im.op[o3]
                    if k3[1] in ('Call', 'CallX', 'Exit'):
                        break
                    if k3[1] == 'Mov' and k3[2] == 'DstImm' and d3 in (1, 2) and d3 not in vals:
                        vals[d3] = imm3
                if vals.get(1) == 24 and vals.get(2) == 8:
                    alloc = c
                break
            if k2[1] in ('Call', 'CallX', 'Exit'):
                break
            if d2 in regX and k2[1] not in ('Store',) and k2[2] not in ('BranchImm', 'BranchReg') and k2[1] != 'Jump':
                break
        if not (alloc and st8 and st16):
            continue
        # the source of the vtable word
        src = resolve_src(p, st8[0], st8[1])
        if src is None:
            refused.append(q)
        else:
            out[q] = src
    return out, refused


def resolve_src(p, at, reg):
    """('const', c) for an LDDW, ('arg', f, i) for f's entry argument r_i, along the
    single-predecessor chain before `at`; None otherwise."""
    im = p.im
    cur = at
    for _ in range(200):
        prs = preds(p, cur)
        f = p.owner(cur)
        if cur == f and 1 <= reg <= 5:
            return ('arg', f, reg)
        if len(prs) != 1:
            return None
        cur = prs[0]
        o, d, s, off, imm = im.ins[cur]
        k = im.op[o]
        if d != reg or k[1] in ('Store', 'Jump') or k[2] in ('BranchImm', 'BranchReg'):
            if k[1] in ('Call', 'CallX') and reg <= 5:
                return None
            continue
        if o == 0x18:
            return ('const', lddw_val(im, cur))
        if k[1] == 'Mov' and k[2] == 'DstSrc' and k[3] == 64:
            reg = s
            continue
        return None
    return None



def write_fns(p):
    """core::fmt::write functions of the program (placeholder_scan.find_write)."""
    from placeholder_scan import find_write
    return sorted({w for w, K in find_write(p.im, p.owner)})


def stored_code(p):
    """Premise A': code addresses a fmt::Argument can hold. A format_args! entry stores its
    formatter (an LDDW-materialized code address) into the frame next to the value pointer; an
    argument array the compiler promotes to a constant keeps (value pointer, formatter) as data
    words. So: every LDDW code address stored to a frame cell within the next eight instructions,
    and every code address named by a data word outside the text and outside the closure's
    vtables whose preceding word is a non-code read-only address (a constant value pointer)."""
    im = p.im
    out = set()
    for q in im.starts:
        if im.ins[q][0] != 0x18:
            continue
        sl = im.slot(lddw_val(im, q))
        if sl is None:
            continue
        d = im.ins[q][1]
        for r in range(q + 2, min(q + 10, len(im.ins))):
            if r not in im.starts:
                continue
            op, dd, s, off, imm = im.ins[r]
            k = im.op[op]
            if k[1] == 'Store' and s == d and dd == 10:
                out.add(sl)
                break
            if dd == d and k[1] != 'Store':
                break
    import specdead
    cwd = os.getcwd()
    os.chdir(M)
    try:
        sp = specdead.Prover(p.name)
        sp.loose_code()
        in_vt = sp.in_vtable
    finally:
        os.chdir(cwd)
    base, N = im.base, len(im.ins)
    for lo, hi, immutable, data in im.regions:
        for o in range((8 - lo % 8) % 8 + 8, len(data) - 7, 8):
            a = lo + o
            if base <= a < base + 8 * N or a in in_vt:
                continue
            sl = im.slot(struct.unpack_from('<Q', data, o)[0])
            if sl is None:
                continue
            prev = struct.unpack_from('<Q', data, o - 8)[0]
            if im.slot(prev) is None and im.ro(prev, 1) is not None:
                out.add(sl)
    return out


def argcall_sites(p, W):
    """CALLX pcs inside core::fmt::write whose target register is a single 8-byte load
    [rX + c] (the formatter of an Argument entry), not a vtable method [[x + k] + j]."""
    im = p.im
    out = {}
    for w in W:
        for c in range(w, p.end_of(w)):
            if c not in im.starts or im.op[im.ins[c][0]][1] != 'CallX':
                continue
            treg = im.ins[c][4] & 0xf if im.v != 3 else im.ins[c][1]
            q, want, chain = c - 1, treg, []
            while q >= w and c - q < 12:
                if q in im.starts:
                    o2, d, s_, off, imm = im.ins[q]
                    kd = im.op[o2]
                    if kd[1] in ('Call', 'CallX', 'Exit', 'Jump') or kd[2] in ('BranchImm', 'BranchReg'):
                        break
                    if d == want and kd[1] != 'Store':
                        if o2 == 0x79:
                            chain.append(off)
                            want = s_
                            if len(chain) == 2:
                                break
                        else:
                            break
                q -= 1
            # a vtable method is two loads ending at slot >= 24 of a loaded vtable
            if len(chain) == 1 or (len(chain) == 2 and chain[0] < 24):
                out[c] = dict(k=chain[0] if chain else None, premise="A'", write=w)
    return out


def analyse(name):
    p = nd.Prog(name)
    im = p.im
    ts, refused = tag_sites(p)
    res = dict(program=name, constructions={str(q): list(v) for q, v in ts.items()})
    if refused:
        res['skipped'] = 'a Custom construction whose vtable source is not resolved'
        res['refused'] = refused
        return p, res
    # no construction at all: under premise C no Custom repr exists, so a tag-1 dispatch has no
    # target (the path through it never runs)
    V, bad = collections.Counter(), []
    argfns = collections.defaultdict(set)
    for q, src in ts.items():
        if src[0] == 'const':
            V[src[1]] += 1
        else:
            argfns[src[1]].add(src[2])
    for f, regs in argfns.items():
        if materialized(p, f):
            bad.append(('materialized', f))
            continue
        for c, g in sorted(im.calls.items()):
            if g == f:
                for r_ in regs:
                    v = reg_def_const(im, c, r_)
                    if v is None:
                        bad.append(('call', c))
                    else:
                        V[v] += 1
    res['ctors'] = {str(f): sorted(r_) for f, r_ in argfns.items()}
    if bad:
        res['skipped'] = 'a constructor whose vtable argument is not a constant at some call'
        res['bad'] = bad
        return p, res
    sites = typed_sites(p)
    if not ts and not sites:
        res['skipped'] = 'no Custom construction and no tag-1 dispatch'
        return p, res
    tg = {}
    for c, sd in sites.items():
        t = set()
        for vt in V:
            w = im.ro(vt + sd['k'], 8)
            if w is None:
                t = None
                break
            if w == 0:
                continue
            sl = im.slot(w)
            if sl is None:
                t = None
                break
            t.add(sl)
        if t is None:
            continue
        tg[c] = sorted(t)
    res.update(vtables=sorted(V), vtable_calls={str(k): v for k, v in V.items()},
               sites={str(c): dict(sites[c], targets=tg[c], premise='C') for c in sorted(tg)})
    if os.environ.get('IOT_ARGS', '1') == '1':
        W = write_fns(p)
        SC = sorted(stored_code(p))
        res['write'] = W
        res['argument_functions'] = len(SC)
        for c, sd in argcall_sites(p, W).items():
            if str(c) not in res['sites']:
                res['sites'][str(c)] = dict(sd, targets=SC)
    if os.environ.get('IOT_THIN', '1') == '1':
        FT = fnptr_tables(p)
        res['fnptr_tables'] = sorted(FT)
        for c, sd in thin_sites(p).items():
            if str(c) in res['sites'] or not FT:
                continue
            t = set()
            for vt in FT:
                w = im.ro(vt + sd['k'], 8)
                if w and im.slot(w) is not None:
                    t.add(im.slot(w))
            if t:
                res['sites'][str(c)] = dict(sd, targets=sorted(t), vtables=sorted(FT))
    return p, res


def check_traces(name, p, res):
    from ipcp_ms import traces_for
    V = set(res['vtables'])
    sites = {int(c): v for c, v in res['sites'].items()}
    loads = {v['load_pc']: (c, v) for c, v in sites.items() if 'load_pc' in v}
    bad, nload, ncall = [], 0, 0
    for tr in traces_for(name, X, M):
        data = Path(tr).read_bytes()
        prev = None
        for o in range(0, len(data) - 95, 96):
            pc = struct.unpack_from('<Q', data, o + 88)[0]
            if prev is not None:
                ppc, pregs = prev
                if ppc in loads:
                    c, v = loads[ppc]
                    val = struct.unpack_from('<Q', data, o + 8 * v['vreg'])[0]
                    nload += 1
                    if val not in (set(v['vtables']) if v.get('premise') == 'C2' else V):
                        bad.append(('vtable', ppc, hex(val)))
                if ppc in sites:
                    ncall += 1
                    if pc not in sites[ppc]['targets']:
                        bad.append(('target', ppc, pc))
            prev = (pc, None)
    return dict(trace_vtable_loads=nload, trace_calls=ncall, trace_bad=bad[:20], trace_bad_count=len(bad))


if __name__ == '__main__':
    outd = Path(os.environ.get('IOT_OUT', '/tmp/wt2/iotyped-out'))
    outd.mkdir(parents=True, exist_ok=True)
    for n in sys.argv[1:]:
        p, res = analyse(n)
        if not res.get('skipped') and os.environ.get('IOT_NOTRACE') != '1':
            res.update(check_traces(n, p, res))
        res['code_sha256'] = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
        (outd / (n + '.json')).write_text(json.dumps(res, indent=1) + '\n')
        print(n, res.get('skipped') or 'constructions %d ctors %s vtables %d sites %d trace loads %s calls %s bad %s' % (
            len(res['constructions']), list(res.get('ctors', {})), len(res['vtables']), len(res['sites']), res.get('trace_vtable_loads'),
            res.get('trace_calls'), res.get('trace_bad_count')), flush=True)
