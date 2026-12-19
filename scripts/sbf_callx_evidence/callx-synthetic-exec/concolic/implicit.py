"""Implicit-flow guidance for the concolic search.

When a run turns away from an open site at a branch whose operands are not
input-dependent, the value it tests was usually set by the path itself: an
error tag, a Result discriminant, a flag written as a constant on one side
of an earlier check. This module walks the trace back from such a branch:

1. data dependence: from the operand register through moves, ALU ops and
   memory (the last store to the address it was loaded from) to the step
   that defined it;
2. control dependence: in the invocation that executed that definition, the
   branches whose other successor can avoid it (the definition does not
   post-dominate them).

The symbolic ones among those branches decide the value, so flipping them is
the way to change it."""
import collections
from functools import lru_cache

MASK = (1 << 64) - 1


class Functions:
    """Intra-procedural CFG and post-dominators per function entry."""

    def __init__(self, im, entries):
        self.im = im
        self.entries = sorted(entries)
        self.cache = {}

    def body(self, f):
        hit = self.cache.get(f)
        if hit is not None:
            return hit
        im = self.im
        seen, todo = {f}, [f]
        while todo:
            u = todo.pop()
            for v in im.after.get(u, ()):
                if v not in seen and len(seen) < 60000:
                    seen.add(v)
                    todo.append(v)
        exits = [u for u in seen if im.op[im.ins[u][0]][1] == 'Exit' or not im.after.get(u)]
        # post-dominator sets by iterative intersection on the reverse CFG
        succ = {u: [v for v in im.after.get(u, ()) if v in seen] for u in seen}
        order = self._postorder(f, succ)
        pdom = {u: None for u in seen}         # None = all nodes
        for e in exits:
            pdom[e] = frozenset([e])
        changed = True
        while changed:
            changed = False
            for u in order:
                if u in exits:
                    continue
                acc = None
                for v in succ[u]:
                    pv = pdom[v]
                    if pv is None:
                        continue
                    acc = pv if acc is None else acc & pv
                new = frozenset([u]) | acc if acc is not None else None
                if new != pdom[u] and new is not None:
                    pdom[u] = new
                    changed = True
        hit = self.cache[f] = (seen, pdom)
        return hit

    @staticmethod
    def _postorder(f, succ):
        out, seen, stack = [], {f}, [(f, iter(succ[f]))]
        while stack:
            u, it = stack[-1]
            nxt = next(it, None)
            if nxt is None:
                out.append(u)
                stack.pop()
            elif nxt not in seen:
                seen.add(nxt)
                stack.append((nxt, iter(succ[nxt])))
        return out

    def postdominates(self, f, a, b):
        """Does a post-dominate b inside function f?"""
        seen, pdom = self.body(f)
        p = pdom.get(b)
        return p is not None and a in p


def frames(im, R):
    """For every step, the step at which its invocation started."""
    start = [0] * len(R)
    stack = [0]
    P = R[:, 11].tolist()
    for t, pc in enumerate(P):
        start[t] = stack[-1]
        kind = im.op[im.ins[pc][0]][1]
        if (kind == 'Call' and pc in im.calls) or kind == 'CallX':
            stack.append(t + 1)
        elif kind == 'Exit' and len(stack) > 1:
            stack.pop()
    return start


def definition(im, R, t, reg, limit=200000):
    """Step that defined reg's value as read at step t: follows moves and
    memory (8/4/2/1-byte loads to the last store of that address). Returns
    (step, kind) with kind 'const', 'alu', 'input', 'syscall', 'return' or
    'unknown'."""
    P = R[:, 11]
    k = t - 1
    lo = max(0, t - limit)
    addr = None
    while k >= lo:
        pc = int(P[k])
        op, d, s, off, imm = im.ins[pc]
        nm, kind, form = im.op[op][:3]
        if addr is None:
            if kind == 'Call' and pc not in im.calls and reg == 0:
                return k, 'syscall'
            if kind in ('Call', 'CallX') and reg <= 5:
                return k, 'return'
            if d == reg and kind not in ('Store', 'Jump', 'Exit', 'Call', 'CallX') and form not in ('BranchImm', 'BranchReg', 'Branch'):
                if kind == 'Load':
                    a = (int(R[k, s]) + off) & MASK
                    if a >> 32 == 4:
                        return k, 'input'
                    if a >> 32 == 1 or a >> 32 == 0:
                        return k, 'const'
                    addr = a
                elif kind == 'LoadImm' or (kind == 'Mov' and form == 'DstImm'):
                    return k, 'const'
                elif kind == 'Mov' and form == 'DstSrc':
                    reg = s
                elif form in ('DstImm', 'DstSrc', 'Dst', 'Endian'):
                    # Tag extraction and similar arithmetic: follow the
                    # destination's earlier value.
                    pass
                else:
                    return k, 'alu'
        else:
            if kind == 'Store':
                a = (int(R[k, d]) + off) & MASK
                n = im.op[op][3] // 8
                if a <= addr < a + n:
                    if form == 'StoreImm':
                        return k, 'const'
                    reg, addr = s, None
                    # The stored register's value is what it held at step k.
                    t = k
            elif kind == 'Call' and pc not in im.calls:
                # memcpy and friends: give up on precise tracking here
                return k, 'syscall'
        k -= 1
    return None, 'unknown'


def decisions(im, R, t, regs, fns, start, symbolic_steps, depth=3):
    """Symbolic branch steps that control the definition of the values the
    branch at step t reads."""
    out = []
    for reg in regs:
        u, kind = definition(im, R, t, reg)
        if u is None:
            continue
        for level in range(depth):
            f0 = start[u]
            entry = int(R[f0, 11])
            pc_u = int(R[u, 11])
            for j in range(u - 1, f0 - 1, -1):
                if start[j] != f0:
                    continue
                pc_j = int(R[j, 11])
                op = im.ins[pc_j][0]
                if im.op[op][2] not in ('BranchImm', 'BranchReg'):
                    continue
                if not fns.postdominates(entry, pc_u, pc_j):
                    if j in symbolic_steps:
                        out.append(j)
                    if len(out) >= 12:
                        return out
            # Nothing symbolic in this invocation: the decision was made by
            # whoever called it; continue from the call site.
            if f0 == 0:
                break
            u = f0 - 1
    return out
