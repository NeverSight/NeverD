"""Exclude bound-only sites behind Formatter-option branches that cannot take the
non-default direction, in programs where specdead.py proved that no format spec
reaching core::fmt::write sets a width or a precision.

Premise F (core::fmt semantics, all versions in the corpus): a Formatter's
options are set when it is constructed (defaults, or a copy of another
Formatter's options), by write's spec loop from a spec table entry, and
temporarily by pointer formatting (alternate, and a width only when alternate
was already set). With every reachable spec table leaving width and precision
Implied, no Formatter ever has a width or a precision; the only bits that
differ from the defaults are those the tables set (the alternate bit), and
pointer formatting, which this script refuses to rely on: a program whose
code stores the pointer-formatting width (usize::BITS / 4 + 2 = 18) anywhere
is skipped.

Which loads read a Formatter option: traces. A Formatter is the object whose
address write passes as r2 to the argument calls (dynamic identification, as in
formatter_guards.py); every executed 1-8 byte load whose address falls in an
option field of such an object is a Formatter-option load. Premise T1: a load
instruction always reads the same field of the same type, so it reads a
Formatter option at every execution.

A branch decided by such a load (through AND/shift/OR with constants) is
evaluated with the default value and with the default plus the bits the spec
tables can set; if both pick the same successor, the other edge is dead. A
bound-only site is excluded when no path from its function's entry reaches it
without a dead edge. Checks: no trace takes a dead edge; no site with an
observed, synthetic or route target is excluded.
Usage: fmtguard.py <program>...  (writes out7/fmtguard/<program>.json)"""
import collections, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import entry, repair  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402

rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
ledger = collections.defaultdict(dict)
for r in rows:
    ledger[r['sample']][r['slot']] = r


def known_targets(r):
    out = set()
    for k in ('observed_targets', 'synthetic_targets', 'route_targets'):
        out |= set(r.get(k) or [])
    if isinstance(r.get('new_static_target'), int):
        out.add(r['new_static_target'])
    for c in r.get('coverage_routes') or []:
        if isinstance(c, dict) and isinstance(c.get('target'), int):
            out.add(c['target'])
    fd = r.get('frame_discipline_route')
    if isinstance(fd, dict) and fd.get('target') is not None:
        out.add(fd['target'])
    return out


def formatter_layout(im, write):
    """Formatter base (frame offset) and default option cells from write's construction stores:
    {(offset from base, width): value}; the buf pointer and vtable cells are excluded."""
    regs, stores = {}, []
    p, n = write, 0
    while n < 20 and p < len(im.ins):
        if p not in im.starts:
            p += 1
            continue
        op, d, s, off, imm = im.ins[p]
        kind = im.op[op]
        if kind[1] == 'Mov' and kind[2] == 'DstImm':
            regs[d] = imm & 0xffffffff
        elif op == 0x18:
            regs[d] = (imm & 0xffffffff) | ((im.ins[p + 1][4] & 0xffffffff) << 32)
        elif kind[1] == 'Store' and d == 10:
            w = kind[3] // 8
            if kind[2] == 'StoreReg':
                if s in regs:
                    stores.append((off, w, regs[s]))
                elif s in (1, 2):
                    stores.append((off, w, ('buf', s)))
            else:
                stores.append((off, w, imm & ((1 << (8 * w)) - 1)))
        elif kind[1] == 'Load' and s == 3:
            break
        p += 1
        n += 1
    bufs = [o for o, w, v in stores if isinstance(v, tuple)]
    if len(bufs) != 2:
        return None
    lo = min(o for o, w, v in stores)
    base = lo
    cells = {(o - base, w): v for o, w, v in stores if not isinstance(v, tuple)}
    vt = [o - base for o, w, v in stores if v == ('buf', 2)]
    return dict(base=base, defaults=cells, buf=sorted(o - base for o in bufs), bufvt=vt[0] if len(vt) == 1 else None)


def default_bytes(defaults):
    out = {}
    for (o, w), v in defaults.items():
        for i in range(w):
            out[o + i] = (v >> (8 * i)) & 0xff
    return out


def spec_extent(prover, im, table_fns, extra, flags_at, bufvt=None):
    """Functions that can see a Formatter whose flags carry the extra bits; (None, reason) when
    the Formatter may escape the direct-call closure of the functions that set the bits."""
    ptr_fns, writer_at = flag_writers(prover, im, extra, flags_at)
    return extent_flow(prover, im, table_fns, ptr_fns, writer_at, flags_at, bufvt)


def flag_writers(prover, im, extra, flags_at):
    """Functions that OR the extra bits into a value stored back over the flags field (pointer
    formatting), or store a plausible flags constant carrying them."""
    ptr_fns = set()
    writer_at = {}
    for pc in im.starts:
        op, d, s_, off, imm = im.ins[pc]
        kind = im.op[op]
        orimm = kind[1] == 'Or' and kind[2] == 'DstImm' and (imm & extra)
        constbits = (op == 0x18 and ((((im.ins[pc + 1][4] & 0xffffffff) << 32) | (imm & 0xffffffff)) & extra)) or \
            (kind[1] == 'Mov' and kind[2] == 'DstImm' and (imm & extra))
        if not (orimm or constbits):
            continue
        # Follow the bits along the straight line (and the fall-through of branches) until a
        # call: `held` registers have them ORed in, `consts` hold them as a constant (which sets
        # them only when ORed in or stored whole; ANDed in, a constant is a mask that keeps
        # bits). A store of either over the flags makes this function a flags writer.
        if orimm:
            held, consts = {d}, {}
        else:
            cv = ((((im.ins[pc + 1][4] & 0xffffffff) << 32) | (imm & 0xffffffff)) if op == 0x18
                  else imm & 0xffffffffffffffff)
            held, consts = set(), {d: cv}
        q, n = pc + (2 if op == 0x18 else 1), 0
        while q in im.starts and n < 24 and (held or consts):
            o2, d2, s2, off2, imm2 = im.ins[q]
            k2 = im.op[o2]
            whole = False
            if k2[1] == 'Store' and k2[2] != 'StoreImm' and s2 in consts and off2 <= flags_at \
                    and flags_at + 4 <= off2 + k2[3] // 8:
                fv = (consts[s2] >> (8 * (flags_at - off2))) & 0xffffffff
                # a stored constant sets the bits only if it is a flags value: packed options
                # always have bit 31 set. The older flags word is only ever ORed into
                # (pointer_fmt_inner: flags |= 1 << Alternate); a whole flags constant is stored
                # only when a Formatter is built, with the default flags (premise F)
                whole = bool(fv & extra) and flags_at == 16 and fv >> 31 == 1
            if k2[1] == 'Store' and k2[2] != 'StoreImm' and (s2 in held or whole) \
                    and off2 <= flags_at < off2 + k2[3] // 8 and d2 != 10:
                ptr_fns.add(prover.owner(pc))
                writer_at.setdefault(prover.owner(pc), []).append((pc, q))
                break
            if k2[1] in ('Call', 'CallX', 'Exit'):
                break
            if k2[1] == 'Jump':
                q = q + 1 + off2
                n += 1
                continue
            if k2[2] in ('BranchImm', 'BranchReg'):
                q += 1
                n += 1
                continue
            if k2[1] == 'Mov' and k2[2] == 'DstSrc':
                if s2 in held:
                    held.add(d2)
                else:
                    held.discard(d2)
                if s2 in consts:
                    consts[d2] = consts[s2]
                else:
                    consts.pop(d2, None)
            elif k2[1] == 'Or' and k2[2] == 'DstSrc' and (s2 in held or (s2 in consts and consts[s2] & extra)):
                held.add(d2)
                consts.pop(d2, None)
            elif k2[2] == 'DstSrc' and s2 in held:
                held.add(d2)
            elif k2[1] in ('Load',) or o2 == 0x18 or (k2[1] == 'Mov' and k2[2] == 'DstImm'):
                held.discard(d2)
                consts.pop(d2, None)
            elif k2[2] in ('DstImm', 'DstSrc') and d2 in consts:
                consts.pop(d2, None)        # arithmetic on the constant: no longer the constant
            q += 2 if o2 == 0x18 else 1
            n += 1
    return ptr_fns, writer_at


def extent_flow(prover, im, table_fns, ptr_fns, writer_at, flags_at, bufvt=None):
    # the Formatter parameter: r2 of an argument function; for a pointer formatter, the parameter
    # through which the flags are written
    flow = set((f, 2) for f in table_fns)
    for f in ptr_fns:
        ks = set()
        for pc in prover.function_pcs(f):
            op, d, s_, off, imm = im.ins[pc]
            kind = im.op[op]
            if kind[1] == 'Store' and off <= flags_at < off + kind[3] // 8:
                v = prover.reg_value(f, pc, d)
                if v is None:
                    return None, 'pointer formatter f%d writes the flags through an unknown base at %d (%s)' % (
                        f, pc, writer_at.get(f))
                ks |= {x[1] for x in v if x[0] == 'arg'}
        if not ks:
            return None, 'pointer formatter f%d: Formatter parameter not found' % f
        flow |= {(f, k) for k in ks}
    todo = list(flow)
    while todo:
        f, k = todo.pop()
        res, why = formatter_taint(prover, im, f, k, flags_at, bufvt)
        if why:
            return None, why
        out = res[0]
        for g, j in out:
            if (g, j) not in flow:
                flow.add((g, j))
                todo.append((g, j))
    return {f for f, k in flow}, 'ok (%d flag writers: %s)' % (len(ptr_fns), sorted(ptr_fns))


def dispatch_methods(prover, im, f, pc):
    """Methods the CALLX at pc can call when the vtables reaching its method load resolve
    (specdead.vtables_at follows stores, spills and parameters; under premise T every vtable that
    flows there is one of the same trait, so the methods share a signature); else None."""
    treg = im.ins[pc][1] if getattr(im, 'v', 0) == 3 else (im.ins[pc][4] & 0xf)
    vts = prover.vtables_at(pc)
    loads = prover._method_loads(f, pc, treg, 0)
    if not vts or not loads:
        return None
    out = set()
    for (lp, br, off) in loads:
        for V in vts:
            w = im.ro(V + off, 8)
            m = im.slot(w) if w is not None else None
            if m is None:
                return None
            out.add(m)
    return out


TAINT_MEMO = {}


def write_method_call(prover, im, f, pc, state, bufvt):
    """Is the CALLX at pc a method of the Formatter's buf: its target is an 8-byte load from a
    vtable that every reaching definition loads from the buf-vtable field of a register holding the
    Formatter pointer? Such a callee is a fmt::Write method (write_str, write_char, write_fmt) of the
    output object, whose parameters are that object and the text (premise T): it never receives the
    Formatter itself, whatever other registers hold."""
    if bufvt is None:
        return False
    treg = im.ins[pc][1] if getattr(im, 'v', 0) == 3 else (im.ins[pc][4] & 0xf)
    loads = prover._method_loads(f, pc, treg, 0)
    if not loads:
        return False
    for (lp, br, off) in loads:
        if off not in (24, 32, 40):
            return False
        ds = prover.defs_of(f, lp, br)
        if not ds:
            return False
        for d in ds:
            if d[0] != 'def':
                return False
            q = d[1]
            op, dd, s_, o2, imm = im.ins[q]
            kind = im.op[op]
            if kind[1] != 'Load' or kind[3] != 64 or q not in state:
                return False
            eregs_q = state[q][4]
            if not (s_ in eregs_q and o2 == bufvt):
                return False
    return True


def formatter_taint(prover, im, f, k, flags_at=None, bufvt=None):
    """Where f's parameter r_k (a Formatter pointer) can go, and where its flags go: forward
    may-taint over f's body. `regs`/`cells`: registers and own-frame cells holding the Formatter
    pointer (moves, arithmetic, spill and reload); `ovals`/`ocells`: registers and own-frame cells
    holding a value loaded from its flags word [flags_at, flags_at + 4).
    Returns (({(callee, param)}, returns_flags), None), or (_, reason) when the pointer or its
    flags may escape: the pointer stored outside f's frame, returned, or given to a dispatched
    call whose vtables do not resolve; the flags stored anywhere but back into the Formatter or a
    spill cell of f; a pointer or flags spill cell kept while a call gets a pointer into f's
    frame. A callee that returns flags taints r0 after the call."""
    key = (prover.name, f, k, flags_at, bufvt)
    if key in TAINT_MEMO:
        r = TAINT_MEMO[key]
        if r is None:                                   # in progress: assume the worst return
            return (set(), True), None
        return r
    TAINT_MEMO[key] = None
    res = _formatter_taint(prover, im, f, k, flags_at, bufvt)
    TAINT_MEMO[key] = res
    return res


def _reloaded_slot(prover, im, f, at, cell):
    """Values of f's 8-byte frame cell `cell` at `at` when every store reaching it copies another
    own-frame cell (an fmt::Argument built by an outlined constructor into a temporary, then moved
    into the Arguments array): the store's register is set in its block by an 8-byte load of
    [r10 + off2], whose stores (and the constants a direct callee's summary always writes there)
    are taken instead. One level; None when anything is unresolved or not a constant."""
    stores = prover._cell_stores(f, at, cell)
    if not stores:
        return None
    out = set()
    for st in stores:
        if st[0] == 'vals':
            out |= {c if isinstance(c, tuple) else ('const', c) for c in st[1]}
            continue
        pc, reg = st
        b = im.block(pc)
        q, src = pc - 1, None
        while q >= b:
            if q in im.starts:
                op, d, s_, off, imm = im.ins[q]
                if d == reg and im.op[op][1] not in ('Store',) and im.op[op][2] not in ('BranchImm', 'BranchReg'):
                    if op == 0x79 and s_ == 10:
                        src = (q, off)
                    break
                if im.op[op][1] in ('Call', 'CallX') and reg <= 5:
                    break
            q -= 1
        if src is None:
            return None
        v2 = prover.spill_values(f, src[0], src[1], 0)
        if not v2:
            st2 = prover._cell_stores(f, src[0], src[1])
            if not st2 or any(x[0] != 'vals' for x in st2):
                return None
            v2 = {c if isinstance(c, tuple) else ('const', c) for x in st2 for c in x[1]}
        if any(x[0] != 'const' for x in v2):
            return None
        out |= set(v2)
    return out or None


def _formatter_taint(prover, im, f, k, flags_at, bufvt=None):
    body = prover.function_pcs(f)
    E = frozenset()
    # (Formatter-derived regs, cells; flags-value regs, cells; exact-copy regs, cells)
    state = {f: (frozenset([k]), E, E, E, frozenset([k]), E)}
    order = [f]
    out = set()
    returns_flags = False

    def flag_load(pc, s_, off, w):
        if flags_at is None:
            return False
        v = prover.reg_value(f, pc, s_)
        if v is None:
            return True
        return any(x[0] == 'arg' and x[1] == k and x[2] + off < flags_at + 4 and flags_at < x[2] + off + w // 8
                   for x in v) or any(x[0] != 'arg' or x[1] != k for x in v if x[0] != 'fp')

    while order:
        pc = order.pop()
        regs, cells, ovals, ocells, eregs, ecells = (set(x) for x in state[pc])
        op, d, s_, off, imm = im.ins[pc]
        mn, kind, form, w, eff = im.op[op]
        if kind == 'Exit':
            if 0 in regs:
                return None, 'f%d may return its Formatter (r%d)' % (f, k)
            if 0 in ovals:
                returns_flags = True
        elif kind in ('Call', 'CallX'):
            frame_ptr = False
            for jj in range(1, 6):
                if kind == 'CallX' and jj == (imm & 0xf):
                    continue
                v = prover.reg_value(f, pc, jj)
                if v is None:
                    frame_ptr = frame_ptr or prover.maybe_frame(f, pc, jj)
                elif any(x[0] == 'fp' for x in v):
                    frame_ptr = True
            # a copy (memcpy) touches only the ranges its arguments name
            is_copy = kind == 'Call' and (pc in prover.memsys or im.calls.get(pc) in prover.memcpy_fns)
            if (cells or ocells) and frame_ptr and not is_copy:
                # premise O (as specdead.call_may_write): a callee reaches f's frame only at
                # non-negative offsets from the frame pointers it is given (the frame-top pointer of
                # the stack-argument convention covers at most the 8 words below it), so spill cells
                # lying entirely below every passed frame pointer stay out of its reach
                fps_, unknown_ = [], False
                for jj in range(1, 6):
                    if kind == 'CallX' and jj == (imm & 0xf):
                        continue
                    v_ = prover.reg_value(f, pc, jj)
                    if v_ is None:
                        unknown_ = unknown_ or prover.maybe_frame(f, pc, jj)
                    else:
                        fps_ += [x[1] for x in v_ if x[0] == 'fp']
                lo_ = min((x if x != 0 else -64) for x in fps_) if fps_ else 0
                if unknown_ or prover.frame_pointer_leaked(f) or any(c + 8 > lo_ for c in (set(cells) | set(ocells))):
                    return None, 'f%d keeps its Formatter (r%d) or its flags in a frame cell while the call at %d gets a frame pointer' % (f, k, pc)
            if is_copy and (cells or ocells):
                # a copy that may overwrite or read a spill cell: only through its own ranges
                ln = prover.reg_value(f, pc, 3)
                for jj in (1, 2):
                    v = prover.reg_value(f, pc, jj)
                    if v is None and prover.maybe_frame(f, pc, jj):
                        return None, 'f%d copies through an unknown frame pointer at %d' % (f, pc)
                    if v and any(x[0] == 'fp' for x in v) and (not ln or len(ln) != 1 or next(iter(ln))[0] != 'const'):
                        return None, 'f%d copies its frame with an unknown length at %d' % (f, pc)
                    if v and ln and len(ln) == 1 and next(iter(ln))[0] == 'const':
                        n0 = next(iter(ln))[1]
                        for x in v:
                            if x[0] != 'fp':
                                continue
                            hit = {c for c in (cells | ocells) if x[1] <= c + 7 and c < x[1] + n0}
                            if jj == 1 and hit:
                                cells -= hit                # overwritten by the copy
                                ocells -= hit
                            if jj == 2 and hit & cells:
                                return None, 'f%d copies a frame cell holding its Formatter at %d' % (f, pc)
                            if jj == 2 and hit & ocells:
                                d1 = prover.reg_value(f, pc, 1)
                                if not (1 in regs) and not (d1 and len(d1) == 1 and next(iter(d1))[0] == 'fp'):
                                    return None, 'f%d copies saved flags out at %d' % (f, pc)
                                if d1 and len(d1) == 1 and next(iter(d1))[0] == 'fp':
                                    dd = next(iter(d1))[1]
                                    ocells |= set(range(dd - (dd % 8), dd + n0, 8)) | {dd}
            r0_flags = False
            r0_fmt = False
            if is_copy and ({1, 2, 3} & regs or {2} & ovals):
                # copy r3 bytes from r2 to r1 (helpers return r1)
                dst = prover.reg_value(f, pc, 1)
                if 1 in regs:
                    r0_fmt = pc in im.calls                 # copies into the Formatter itself
                if 2 in regs or 2 in ovals:
                    if 1 in regs:
                        pass                                # Formatter to Formatter
                    elif dst is not None and len(dst) == 1 and next(iter(dst))[0] == 'fp':
                        ln = prover.reg_value(f, pc, 3)
                        if not ln or len(ln) != 1 or next(iter(ln))[0] != 'const':
                            return None, 'f%d copies its Formatter (r%d) with an unknown length at %d' % (f, k, pc)
                        d0, n0 = next(iter(dst))[1], next(iter(ln))[1]
                        ocells |= set(range(d0 - (d0 % 8), d0 + n0, 8)) | {d0}
                    else:
                        return None, 'f%d copies its Formatter (r%d) out at %d' % (f, k, pc)
                regs -= {0, 1, 2, 3, 4, 5}
                ovals -= {0, 1, 2, 3, 4, 5}
                eregs -= {0, 1, 2, 3, 4, 5}
                if r0_fmt:
                    regs.add(0)
                for q in prover.succs(pc):
                    if q not in body:
                        continue
                    nxt = (frozenset(regs), frozenset(cells), frozenset(ovals), frozenset(ocells), frozenset(eregs & regs), frozenset(ecells & cells))
                    if q in state:
                        old = state[q]
                        if all(a <= b for a, b in zip(nxt, old)):
                            continue
                        nxt = tuple(a | b for a, b in zip(nxt, old))
                    state[q] = nxt
                    order.append(q)
                continue
            for jj in range(1, 6):
                if kind == 'CallX' and jj == (imm & 0xf):
                    continue
                if jj not in regs:
                    continue
                if kind == 'CallX' and write_method_call(prover, im, f, pc, state, bufvt):
                    continue                    # a Write method of the Formatter's buf: never the Formatter
                if kind == 'CallX':
                    ms = dispatch_methods(prover, im, f, pc)
                    if ms is None:
                        return None, 'f%d hands its Formatter (r%d) to the dispatched call at %d' % (f, k, pc)
                    for m in ms:
                        out.add((m, jj))
                        sub, why = formatter_taint(prover, im, m, jj, flags_at, bufvt)
                        if why:
                            return None, why
                        r0_flags = r0_flags or sub[1]
                    continue
                if pc in im.calls:
                    g = im.calls[pc]
                    out.add((g, jj))
                    sub, why = formatter_taint(prover, im, g, jj, flags_at, bufvt)
                    if why:
                        return None, why
                    r0_flags = r0_flags or sub[1]
            regs -= {0, 1, 2, 3, 4, 5}
            ovals -= {0, 1, 2, 3, 4, 5}
            eregs -= {0, 1, 2, 3, 4, 5}
            if r0_flags:
                ovals.add(0)
        elif kind == 'Store':
            base = prover.reg_value(f, pc, d)
            exact = base is not None and len(base) == 1 and next(iter(base))[0] == 'fp'
            cell = next(iter(base))[1] + off if exact else None
            into_fmt = d in regs or (base is not None and base and all(x[0] == 'arg' and x[1] == k for x in base))
            if form != 'StoreImm' and s_ in regs:
                if not exact or w != 64:
                    return None, 'f%d stores its Formatter (r%d) at %d' % (f, k, pc)
                cells.add(cell)
                if s_ in eregs:
                    ecells.add(cell)
                else:
                    ecells.discard(cell)
            elif exact and w == 64:
                cells.discard(cell)
                ecells.discard(cell)
            if base is None or (exact and w != 64):
                # a store whose frame target is unknown or partial may change an exact spill
                if base is None and prover.maybe_frame(f, pc, d):
                    ecells.clear()
                elif exact:
                    ecells = {c for c in ecells if not (cell - 7 <= c < cell + w // 8)}
            if form != 'StoreImm' and s_ in ovals:
                if into_fmt:
                    pass                                # written back into the Formatter itself
                elif exact:
                    ocells.add(cell)
                else:
                    return None, 'f%d copies its Formatter\'s flags (r%d) out at %d' % (f, k, pc)
            elif exact:
                ocells = {c for c in ocells if not (cell <= c < cell + w // 8)} if w == 64 else ocells
        elif kind == 'Load' and s_ in regs:
            # a load through the Formatter pointer reads one of its fields: never the pointer
            # itself and never a cell of f's frame (the Formatter lives in an older frame)
            regs.discard(d)
            eregs.discard(d)
            if flag_load(pc, s_, off, w):
                ovals.add(d)
            else:
                ovals.discard(d)
        elif kind == 'Load':
            base = prover.reg_value(f, pc, s_)
            hit = ohit = False
            if base is None:
                hit = bool(cells) and prover.maybe_frame(f, pc, s_)
                ohit = bool(ocells) and prover.maybe_frame(f, pc, s_)
            else:
                hit = any(x[0] == 'fp' and any(x[1] + off < c + 8 and c < x[1] + off + w // 8 for c in cells)
                          for x in base)
                ohit = any(x[0] == 'fp' and any(x[1] + off < c + 8 and c < x[1] + off + w // 8 for c in ocells)
                           for x in base)
            if s_ in regs and flag_load(pc, s_, off, w):
                ohit = True
            if hit:
                regs.add(d)
            else:
                regs.discard(d)
            # exact only when every cell the load may read holds an exact copy
            exact_hit = False
            if base is not None and hit and w == 64 and len(base) == 1 and next(iter(base))[0] == 'fp':
                c0 = next(iter(base))[1] + off
                exact_hit = c0 in ecells
            if exact_hit:
                eregs.add(d)
            else:
                eregs.discard(d)
            if ohit:
                ovals.add(d)
            else:
                ovals.discard(d)
        elif op == 0x18 or (kind == 'Mov' and form == 'DstImm'):
            regs.discard(d)
            ovals.discard(d)
            eregs.discard(d)
        elif kind == 'Mov' and form == 'DstSrc':
            for S in (regs, ovals, eregs):
                if s_ in S:
                    S.add(d)
                else:
                    S.discard(d)
        elif form == 'DstSrc':
            if s_ in regs:
                regs.add(d)
            if s_ in ovals:
                ovals.add(d)
            eregs.discard(d)
        elif d < 11 and kind not in ('Store', 'Jump', 'Exit', 'Call', 'CallX') and \
                form not in ('BranchImm', 'BranchReg'):
            eregs.discard(d)                    # arithmetic on the pointer: no longer exact
        # Dst/DstImm arithmetic keeps the taint of d
        for q in prover.succs(pc):
            if q not in body:
                continue
            nxt = (frozenset(regs), frozenset(cells), frozenset(ovals), frozenset(ocells), frozenset(eregs & regs), frozenset(ecells & cells))
            if q in state:
                old = state[q]
                if all(a <= b for a, b in zip(nxt, old)):
                    continue
                nxt = tuple(a | b for a, b in zip(nxt, old))
            state[q] = nxt
            order.append(q)
    return (out, returns_flags), None


def analyse(name):
    sd = json.loads((M / 'relocated/out7/specdead' / (name + '.json')).read_text())
    # proven: every Arguments reaching write has no spec table or one of the recorded tables
    # (tables may set widths and precisions; their effect is confined to the spec extent below)
    ok = [r for r in sd if (r.get('tables_known') or r.get('wp_implied')) and r.get('reachable', True) is not False]
    proven = bool(ok) and len(sd) == len(ok)
    if not proven:
        ok = [r for r in sd if r.get('write') and r.get('reachable', True) is not False]
        if not ok:
            return dict(skipped='width/precision property not proven (no write)')
    im = entry.Image(name)
    own = repair.owner_index(im)
    W = ok[0]['write']
    lay = formatter_layout(im, W)
    if lay is None:
        return dict(skipped='Formatter construction not recognized')
    dbytes = default_bytes(lay['defaults'])
    # where the flags live: the packed options word, or one half of the fill/flags word
    if (16, 8) in lay['defaults'] and (lay['defaults'][(16, 8)] & 0xffffffff) in (0xe0000020, 0x60000020):
        flags_at = 16
    elif (48, 8) in lay['defaults']:
        flags_at = 52 if (lay['defaults'][(48, 8)] & 0xffffffff) == 0x20 else 48
    else:
        return dict(skipped='flags field not located')
    xbytes = dict(dbytes)
    extra = 0
    dflags = sum(dbytes.get(flags_at + i, 0) << (8 * i) for i in range(4))
    for r in ok:
        for t in (r.get('tables') or {}).values():
            for fl in t['flags']:
                extra |= (fl ^ dflags) if flags_at == 16 else fl
    for i in range(4):
        xbytes[flags_at + i] = xbytes.get(flags_at + i, 0) | ((extra >> (8 * i)) & 0xff)
    # tables that give a width or a precision: in the older layout the Option tags (width at 0,
    # precision at 16) may be Some (1) inside the spec extent; in the packed layout presence is in
    # the flag bits (already in `extra`) and the u16 values at 20..24 are unknown there
    counts = any(t.get('counts') for r in ok for t in (r.get('tables') or {}).values())
    unknown_bytes = set()
    if counts:
        if flags_at == 16:
            unknown_bytes = {20, 21, 22, 23}
        else:
            for o in (0, 16):
                if (o, 8) in lay['defaults']:
                    xbytes[o] = xbytes.get(o, 0) | 1
    # Formatter::pad_integral pads a signed-aware zero-padded number by setting fill '0' and
    # align Right on the Formatter while it writes (restoring them after); that needs a width and the
    # sign-aware zero-pad flag (bit 3). With such a table, inside the spec extent the fill and the
    # align fields are not the defaults either (the packed layout keeps them in the options word,
    # whose writers the flag-writer analysis sees).
    zero_pad = counts and any(fl & 8 for r in ok for t in (r.get('tables') or {}).values() for fl in t['flags'])
    if zero_pad and flags_at != 16:
        for o in range(0, 64, 4):
            if o in range(flags_at, flags_at + 4):
                continue
            if [dbytes.get(o + i) for i in range(4)] == [0x20, 0, 0, 0]:
                unknown_bytes |= {o, o + 1, o + 2, o + 3}            # fill
        unknown_bytes |= {o for o, v in dbytes.items() if v == 3 and o not in range(flags_at, flags_at + 4)}   # align
    opt_offsets = {o for o in dbytes if o not in range(lay['buf'][0], lay['buf'][0] + 16)}
    import specdead
    prover = specdead.Prover(name)
    # dynamic Formatter identification and option loads
    arg_calls = set()
    for pc in im.starts:
        if own(pc) == W and im.op[im.ins[pc][0]][1] == 'CallX':
            arg_calls.add(pc)
    opt_loads = collections.defaultdict(set)
    fptr_loads = set()
    seeds = set()
    traces = traces_for(name, X, M)
    executed_edges = set()
    executed_slots = set()
    for tr in traces:
        data = Path(tr).read_bytes()
        R = [struct.unpack_from('<12Q', data, o) for o in range(0, len(data) - 95, 96)]
        # A Formatter lives in the frame of the write activation that built it, and only while
        # that activation is on the stack (stack memory is reused afterwards).
        live = {}                                   # Formatter address -> call depth of its write
        depth = 0
        for i, row in enumerate(R):
            pc = row[11]
            executed_slots.add(pc)
            if i + 1 < len(R):
                executed_edges.add((pc, R[i + 1][11]))
            if pc not in im.starts:
                continue
            if pc == W:
                live[(row[10] + lay['base']) & ((1 << 64) - 1)] = depth
            op, d, s, off, imm = im.ins[pc]
            kind = im.op[op]
            if pc in arg_calls and row[2] == (row[10] + lay['base']) & ((1 << 64) - 1) and i + 1 < len(R):
                seeds.add((R[i + 1][11], 2))        # an argument function: its r2 is &mut Formatter
            if kind[1] == 'Load' and live:
                a = (row[s] + off) & ((1 << 64) - 1)
                w = kind[3] // 8
                for F in live:
                    rel = a - F
                    if all((rel + j) in opt_offsets for j in range(w)):
                        opt_loads[pc].add((rel, w))
                if w == 8 and i + 1 < len(R) and R[i + 1][d] in live:
                    fptr_loads.add(pc)              # this load yields a Formatter pointer
            if kind[1] in ('CallX',) or (kind[1] == 'Call' and pc in im.calls):
                depth += 1
            elif kind[1] == 'Exit':
                depth -= 1
                for F in [F for F, dd in live.items() if dd > depth]:
                    del live[F]
    # Premise T: compiled calls are type-correct. A function whose parameter r_k is a
    # Formatter passes a Formatter wherever it hands that parameter on unchanged. The same
    # compiled function (same shape, fmttype.py) has the same parameter types in every program.
    import glob as _glob
    from fmttype import shape_of
    shapes = collections.defaultdict(set)
    for tf in _glob.glob(str(M / 'relocated/out7/fmt-typed-shapes*.json')):
        for k, regs in json.loads(Path(tf).read_text()).items():
            shapes[k] |= set(regs)
    if shapes:
        for f in sorted({prover.owner(pc) for pc in im.starts if prover.reachable(pc)}):
            if len(prover.function_pcs(f)) < 20:
                continue                  # tiny wrappers differ mostly in the call they make
            sh = shape_of(prover, f)
            for k in shapes.get(sh, ()):
                seeds.add((f, k))
    # Static seeds: the argument functions stored at every Arguments construction specdead.py
    # visited (each is called only by write's argument loop, with the Formatter in r2).
    K0 = ok[0]['field']
    a_off = 16 if K0 == 32 else 32
    for r in ok:
        for (af, aat, acell) in r.get('arg_sites') or []:
            base0 = acell - K0
            ap = prover.spill_values(af, aat, base0 + a_off, 0)
            ln = prover.spill_values(af, aat, base0 + a_off + 8, 0)
            if not ap or not ln or len(ap) != 1 or len(ln) != 1:
                continue
            (apv,), (lnv,) = tuple(ap), tuple(ln)
            if apv[0] != 'fp' or lnv[0] != 'const' or lnv[1] > 32:
                continue
            for i in range(lnv[1]):
                fv = prover.spill_values(af, aat, apv[1] + 16 * i + 8, 0)
                if fv and len(fv) == 1 and next(iter(fv))[0] == 'const':
                    sl = im.slot(next(iter(fv))[1])
                    if sl is not None:
                        seeds.add((sl, 2))
    # Premise A (specdead.argfn_sites, checked by argfn_check.py): every argument function is
    # called only by write's argument loop, which passes the Formatter in r2.
    for f in sorted(prover.lddw_of):
        if prover.argfn_sites(f):
            seeds.add((f, 2))
    typed = set(seeds)
    todo = list(seeds)
    while todo:
        f, k = todo.pop()
        for pc in prover.function_pcs(f):
            if pc in im.calls:
                for j in range(1, 6):
                    v = prover.reg_value(f, pc, j)
                    if v == {('arg', k, 0)} and (im.calls[pc], j) not in typed:
                        typed.add((im.calls[pc], j))
                        todo.append((im.calls[pc], j))
            elif im.op[im.ins[pc][0]][1] == 'CallX':
                # a dispatched call handing the Formatter on: its methods (vtables resolved) get it
                treg = im.ins[pc][1] if getattr(im, 'v', 0) == 3 else (im.ins[pc][4] & 0xf)
                js = [j for j in range(1, 6) if j != treg and prover.reg_value(f, pc, j) == {('arg', k, 0)}]
                if not js:
                    continue
                ms = dispatch_methods(prover, im, f, pc)
                for m in ms or ():
                    for j in js:
                        if (m, j) not in typed:
                            typed.add((m, j))
                            todo.append((m, j))
    # loads through a typed parameter at an option offset are option loads
    for f, k in typed:
        for pc in prover.function_pcs(f):
            op, d, s_, off, imm = im.ins[pc]
            kind = im.op[op]
            if kind[1] != 'Load':
                continue
            v = prover.reg_value(f, pc, s_)
            if v and len(v) == 1:
                x = next(iter(v))
                if x[0] == 'arg' and x[1] == k:
                    rel, w = x[2] + off, kind[3] // 8
                    if all((rel + j) in opt_offsets for j in range(w)):
                        opt_loads[pc].add((rel, w))
    # Pointer formatting sets a width (usize::BITS / 4 + 2 = 18) only when alternate is already
    # set, and alternate is set only while an argument paired with one of the tables is formatted.
    # Such an argument function reaches other code through direct calls and Write methods (which
    # never format pointers): refuse the program if that direct-call closure stores 18 anywhere.
    K = ok[0]['field']
    args_off = 16 if K == 32 else 32
    table_fns = set()
    for r in ok:
        # every table the proof accepted must have a site whose arguments are read below
        sited = set()
        for ts in r.get('table_sites') or []:
            taddr = ts[3]
            sited.add(hex(taddr) if isinstance(taddr, int) else str(tuple(taddr)))
        unsited = sorted(set(r.get('tables') or {}) - sited)
        if unsited:
            return dict(skipped='spec tables without a site: %s' % unsited[:4])
        for ts in r.get('table_sites') or []:
            tf, tpc, tcell, taddr = ts[:4]
            via = ts[4] if len(ts) > 4 else None
            base = tcell - K
            if via is not None:
                # along the paths through the store of this table (other arms share the call)
                ap = prover.spill_values_via(tf, tpc, base + args_off, via)
                ln = prover.spill_values_via(tf, tpc, base + args_off + 8, via)
            else:
                ap = prover.spill_values(tf, tpc, base + args_off, 0)
                ln = prover.spill_values(tf, tpc, base + args_off + 8, 0)
            if not ap or not ln or len(ap) != 1 or len(ln) != 1:
                return dict(skipped='arguments of the spec table at %d not resolved' % tpc)
            (apv,), (lnv,) = tuple(ap), tuple(ln)
            if apv[0] != 'fp' or lnv[0] != 'const':
                return dict(skipped='arguments of the spec table at %d not in the frame' % tpc)
            for i in range(lnv[1]):
                if via is not None:
                    fv = prover.spill_values_via(tf, tpc, apv[1] + 16 * i + 8, via)
                else:
                    fv = prover.spill_values(tf, tpc, apv[1] + 16 * i + 8, 0)
                if not fv:
                    fv = _reloaded_slot(prover, im, tf, tpc, apv[1] + 16 * i + 8)
                if not fv or len(fv) != 1 or next(iter(fv))[0] != 'const':
                    return dict(skipped='argument function %d of the table at %d unknown' % (i, tpc))
                fn = im.slot(next(iter(fv))[1])
                table_fns.add(fn)
                seen, todo = {fn}, [fn]
                while todo:
                    g = todo.pop()
                    for pc in prover.function_pcs(g):
                        op, d, s_, off, imm = im.ins[pc]
                        kind = im.op[op]
                        if kind[1] == 'Store':
                            v = {('const', imm)} if kind[2] == 'StoreImm' else prover.reg_value(g, pc, s_)
                            if v and ('const', 18) in v:
                                return dict(skipped='argument function f%d may format a pointer (store at %d)' % (fn, pc))
                        if pc in im.calls and im.calls[pc] not in seen:
                            seen.add(im.calls[pc])
                            todo.append(im.calls[pc])
    if not proven:
        # typing only: record this program's typed shapes for the others, then stop
        my = collections.defaultdict(set)
        for pc in fptr_loads:
            f = prover.owner(pc)
            pcs = sorted(prover.function_pcs(f))
            if len(pcs) >= 20 and pc in pcs:
                my[shape_of(prover, f)].add(pcs.index(pc))
        (M / 'relocated/out7' / ('fmt-ptr-loads-%s.json' % name)).write_text(
            json.dumps({k: sorted(v) for k, v in my.items()}) + '\n')
        return dict(skipped='width/precision property not proven (typing recorded)', ptr_loads=len(fptr_loads))
    # Loads whose base comes (through moves) from a Formatter-pointer load read the Formatter
    # at their offset (premise T1). Shapes carry these instructions across programs.
    import glob as _g2
    shape_ptr = collections.defaultdict(set)
    for tf in _g2.glob(str(M / 'relocated/out7/fmt-ptr-loads*.json')):
        for k, idxs in json.loads(Path(tf).read_text()).items():
            shape_ptr[k] |= set(idxs)
    funcs = sorted({prover.owner(pc) for pc in im.starts if prover.reachable(pc)})
    for f in funcs:
        pcs = sorted(prover.function_pcs(f))
        if len(pcs) >= 20 and shape_ptr:
            idxs = shape_ptr.get(shape_of(prover, f), ())
            for i in idxs:
                if i < len(pcs):
                    fptr_loads.add(pcs[i])
    my_shapes = collections.defaultdict(set)
    for pc in fptr_loads:
        f = prover.owner(pc)
        pcs = sorted(prover.function_pcs(f))
        if len(pcs) >= 20 and pc in pcs:
            my_shapes[shape_of(prover, f)].add(pcs.index(pc))
    (M / 'relocated/out7' / ('fmt-ptr-loads-%s.json' % name)).write_text(
        json.dumps({k: sorted(v) for k, v in my_shapes.items()}) + '\n')
    for pc in list(fptr_loads):
        f = prover.owner(pc)
        dst = im.ins[pc][1]
        for q in prover.function_pcs(f):
            op, d, s_, off, imm = im.ins[q]
            kind = im.op[op]
            if kind[1] != 'Load' or q == pc:
                continue
            ds = prover.defs_of(f, q, s_)
            if ds and all(x[0] == 'def' and (x[1] == pc and s_ == dst) for x in ds):
                w = kind[3] // 8
                if all((off + j) in opt_offsets for j in range(w)):
                    opt_loads[q].add((off, w))
    # pointer formatting sets a width (usize::BITS / 4 + 2): refuse programs where code stores
    # into a typed Formatter's width cells
    width_cells = set(range(0, 16)) if flags_at != 16 else {20, 21}
    for f, k in typed:
        for pc in prover.function_pcs(f):
            op, d, s_, off, imm = im.ins[pc]
            kind = im.op[op]
            if kind[1] == 'Store':
                v = prover.reg_value(f, pc, d)
                if v and any(x[0] == 'arg' and x[1] == k and (x[2] + off) in width_cells for x in v):
                    return dict(skipped='a Formatter width is written at %d (pointer formatting)' % pc)
    # Spec extent (premise F): a Formatter's flags differ from the defaults only while write's
    # spec loop has set them from a table and calls the argument function paired with it, and
    # while pointer formatting has set the alternate bit and calls the hex formatter. Only code
    # that can reach that Formatter sees the bits: the argument functions and the pointer
    # formatters, and the functions they hand their Formatter on to by direct call. Refused
    # (all code then sees the bits) if such a function hands the Formatter to a dispatched call,
    # stores it, or returns it.
    # pointer formatting sets alternate (and zero-pad and a width when alternate was already set)
    # whatever the tables say: always look for writers of those bits
    ptr_bits = (0x800000 | 0x1000000) if flags_at == 16 else (4 | 8)
    ptr_fns, writer_at = flag_writers(prover, im, extra | ptr_bits, flags_at)
    ext_fns, ext_why = extent_flow(prover, im, table_fns, ptr_fns, writer_at, flags_at, lay.get('bufvt'))
    if ptr_fns:
        # a flag writer exists (or the extent failed): its bits, and a width, may be seen there
        for i in range(4):
            xbytes[flags_at + i] = xbytes.get(flags_at + i, 0) | ((ptr_bits >> (8 * i)) & 0xff)
        if flags_at == 16:
            unknown_bytes |= {20, 21, 22, 23}
            for i in range(4):
                xbytes[flags_at + i] |= (0x8000000 >> (8 * i)) & 0xff
        elif (0, 8) in lay['defaults']:
            xbytes[0] = xbytes.get(0, 0) | 1
    if not (extra or counts) and ext_fns is not None and ext_why.startswith('ok (0 '):
        ext_why = 'no extra bits (no flag writer)'
        ext_fns = set()
    ext_pcs = None
    if ext_fns is not None:
        ext_fns = ext_fns | {W}            # write itself holds the Formatter whose flags it sets
        ext_pcs = set()
        for g in ext_fns:
            ext_pcs |= prover.function_pcs(g)
    # decide branches fed by option loads
    dead = set()
    decided = {}
    for lpc, fields in opt_loads.items():
        if len(fields) != 1:
            continue
        (rel, w), = fields
        dval = sum(dbytes[rel + j] << (8 * j) for j in range(w))
        xval = sum(xbytes[rel + j] << (8 * j) for j in range(w))
        inside = ext_pcs is None or lpc in ext_pcs
        if inside and any((rel + j) in unknown_bytes for j in range(w)):
            continue                                    # a width or precision value: unknown here
        vals = {dval, xval} if inside else {dval}
        d0 = im.ins[lpc][1]
        reg_vals = {d0: vals}
        p = lpc + 1
        steps = 0
        while p in im.starts and steps < 8:
            op, d, s, off, imm = im.ins[p]
            mn, kind, form, ww, eff = im.op[op]
            if form in ('BranchImm', 'BranchReg'):
                if d in reg_vals and (form == 'BranchImm'):
                    m = (1 << ww) - 1
                    y = (imm & 0xffffffff)
                    y = y - (1 << 32) if y >> 31 else y
                    outs = set()
                    for x in reg_vals[d]:
                        xx, yy = x & m, y & m
                        sx = xx - (1 << ww) if xx >> (ww - 1) else xx
                        sy = yy - (1 << ww) if yy >> (ww - 1) else yy
                        res = {'Eq': xx == yy, 'Ne': xx != yy, 'UGt': xx > yy, 'UGe': xx >= yy, 'ULt': xx < yy,
                               'ULe': xx <= yy, 'SGt': sx > sy, 'SGe': sx >= sy, 'SLt': sx < sy, 'SLe': sx <= sy,
                               'Set': (xx & yy) != 0}.get(kind)
                        outs.add(res)
                    if len(outs) == 1 and None not in outs:
                        taken = p + 1 + off
                        fall = p + 1
                        live = taken if outs == {True} else fall
                        deadto = fall if outs == {True} else taken
                        if deadto != live:
                            dead.add((p, deadto))
                            decided[p] = dict(load=lpc, field=[rel, w], values=sorted(vals), live=live)
                break
            if kind in ('Call', 'CallX', 'Exit', 'Jump', 'Store'):
                if kind == 'Store':
                    p += 1
                    steps += 1
                    continue
                break
            if d in reg_vals and form == 'DstImm' and kind in ('And', 'RSh', 'LSh', 'Or', 'Add', 'Sub', 'Xor'):
                yy = imm
                new = set()
                for x in reg_vals[d]:
                    if kind == 'And': r = x & (yy & 0xffffffffffffffff)
                    elif kind == 'Or': r = x | (yy & 0xffffffffffffffff)
                    elif kind == 'Xor': r = x ^ (yy & 0xffffffffffffffff)
                    elif kind == 'RSh': r = x >> yy
                    elif kind == 'LSh': r = (x << yy) & ((1 << 64) - 1)
                    elif kind == 'Add': r = (x + yy) & ((1 << 64) - 1)
                    else: r = (x - yy) & ((1 << 64) - 1)
                    new.add(r & ((1 << ww) - 1))
                reg_vals[d] = new
            elif kind == 'Mov' and form == 'DstSrc' and s in reg_vals:
                reg_vals[d] = set(reg_vals[s])
            elif d in reg_vals or (form == 'DstSrc' and s in reg_vals):
                reg_vals.pop(d, None)
            elif kind == 'Load':
                reg_vals.pop(d, None)
            p += 1
            steps += 1
    for r in ok:
        if r.get('dead_spec'):
            # the spec test of write: the 8-byte load of [r3 + K] and the zero test on it
            K_ = r['field']
            p_ = r['write']
            for _ in range(24):
                if p_ in im.starts:
                    op, d, s_, off, imm = im.ins[p_]
                    kind = im.op[op]
                    if kind[1] == 'Load' and s_ == 3 and off == K_ and kind[3] == 64:
                        q = p_ + 1
                        while q < p_ + 5:
                            if q in im.starts:
                                o2, d2, s2, off2, imm2 = im.ins[q]
                                k2 = im.op[o2]
                                if k2[2] == 'BranchImm' and d2 == d and imm2 == 0 and k2[1] in ('Eq', 'Ne'):
                                    some = q + 1 + off2 if k2[1] == 'Ne' else q + 1
                                    dead.add((q, some))
                                    break
                            q += 1
                        break
                p_ += 1
    bad = sorted(e for e in dead if e in executed_edges)
    if bad:
        return dict(skipped='a trace takes an edge judged dead', edges=bad[:10])
    # whole-program reachability (relocated closure rules) without the dead edges: a code
    # address materialized only in dead code is no longer released
    # the range analysis's dead edges (rangedead.py, when its own checks passed) also hold
    import reclose
    rd = M / 'relocated/out7/rangedead' / (name + '.json')
    rdead = set()
    if rd.exists():
        rj = json.loads(rd.read_text())
        if not rj.get('skipped'):
            rdead = set(map(tuple, rj['dead_edges']))
    Rr = reclose.closure(name, frozenset(map(tuple, dead)) | frozenset(rdead))
    bound = sorted(s for s, r in ledger[name].items()
                   if r['disposition'] in ('relocated_closure_target_bound', 'formatter_option_unreachable'))
    excluded = [site for site in bound if site not in Rr]
    exec_missing = sorted(p for p in executed_slots if p in im.starts and p not in Rr)
    if exec_missing:
        return dict(skipped='executed slots unreached without the dead edges', slots=exec_missing[:10])
    known = [s for s in excluded if known_targets(ledger[name][s])]
    if known:
        return dict(skipped='would exclude a site with a known target', sites=known)
    lay = dict(lay, defaults={'%d:%d' % k: v for k, v in lay['defaults'].items()})
    return dict(write=W, formatter=lay, flags_at=flags_at, extra_bits=extra,
                spec_extent=(sorted(ext_fns) if ext_fns is not None else None), spec_extent_note=ext_why,
                typed=sorted(typed), option_loads=len(opt_loads), dead_edges=sorted(dead),
                decided={str(k): v for k, v in decided.items()}, excluded=excluded, bound=len(bound),
                range_dead_edges=len(rdead))


def main():
    outd = M / 'relocated/out7/fmtguard'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        try:
            r = analyse(n)
        except FileNotFoundError:
            r = dict(skipped='no specdead result')
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1, default=str) + '\n')
        print(n, r.get('skipped') or ('excluded %d of %d bound-only; %d dead edges, %d option loads' %
                                      (len(r['excluded']), r['bound'], len(r['dead_edges']), r['option_loads'])), flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
