"""The seek engine with unsigned branch facts on unknown registers.

Registers carry a twelfth element: facts (reg, lo, hi, excluded) learned from
64-bit unsigned or equality branches against a constant while the register is
unknown. A branch side that contradicts them is pruned; a path whose both
sides contradict them is dropped. Writing a register drops its facts; a call
drops r0-r5's. Facts only prune infeasible paths, so every candidate still
goes through the independent checker and native certification."""
from seek import *  # noqa: F401,F403
FACTS = '''
U64 = (1 << 64) - 1
def _get(facts, r):
    for t in facts:
        if t[0] == r:
            return t[1], t[2], t[3]
    return 0, U64, ()
def _set(facts, r, lo, hi, ex):
    rest = tuple(t for t in facts if t[0] != r)
    if lo == 0 and hi == U64 and not ex:
        return rest
    return tuple(sorted(rest + ((r, lo, hi, tuple(sorted(set(ex))[-8:])),)))
def _drop(facts, regs_):
    return tuple(t for t in facts if t[0] not in regs_)
def _side(k, c, taken, lo, hi, ex):
    """New (lo, hi, ex) on this side, or None when impossible."""
    eq = (k == 'Eq') == taken if k in ('Eq', 'Ne') else None
    if eq is True:
        return (c, c, ()) if lo <= c <= hi and c not in ex else None
    if eq is False:
        if lo == hi == c:
            return None
        return lo, hi, ex + (c,)
    if k in ('UGt', 'UGe', 'ULt', 'ULe'):
        gt = {'UGt': (True, 1), 'UGe': (True, 0), 'ULt': (False, 1), 'ULe': (False, 0)}[k]
        upper, strict = gt
        if not taken:          # negate: > -> <=, >= -> <, < -> >=, <= -> >
            upper, strict = (not upper), (1 - strict)
        if upper:              # d > c (strict) or d >= c
            lo = max(lo, c + strict)
        else:                  # d < c (strict) or d <= c
            hi = min(hi, c - strict) if c - strict >= 0 else -1
        if lo > hi or (lo == hi and lo in ex):
            return None
        return lo, hi, ex
    return lo, hi, ex
'''
script_c = FACTS + script
script_c = script_c.replace(
    "queue=[(0,next(serial),seed,first.copy(),initial.copy(),(),(),0)]",
    "queue=[(0,next(serial),seed,(list(first)+[()]) if len(first)==11 else list(first),initial.copy(),(),(),0)]")
old_branch = """        take=True if k=='Jump' else branch(k,w,regs[d],regs[s] if form=='BranchReg' else i&mask)"""
assert script_c.count(old_branch) == 1
script_c = script_c.replace(old_branch, old_branch + """
        _c = (i&mask) if form=='BranchImm' else (regs[s] if form=='BranchReg' and isinstance(regs[s],int) else None)
        _track = k!='Jump' and w==64 and regs[d] is None and _c is not None and pc+1+off!=nxt
        if _track:
         _lo,_hi,_ex = _get(regs[11],d)
         _t = _side(k,_c,True,_lo,_hi,_ex); _f = _side(k,_c,False,_lo,_hi,_ex)
         if _t is None and _f is None: break
         if take is None and _t is None: take=False
         elif take is None and _f is None: take=True""")
old_succ = """         choices.append((vertex,r2,mem.copy(),frames))
        break"""
assert script_c.count(old_succ) == 1
script_c = script_c.replace(old_succ, """         if _track:
          _n = _side(k,_c,vertex!=nxt,_lo,_hi,_ex)
          if _n is None: continue
          r2[11] = _drop(r2[11],(d,)) if r2[d] is not None else _set(r2[11],d,*_n)
         choices.append((vertex,r2,mem.copy(),frames))
        break""")
old_next = """       else:regs[d]=None
       pc=nxt"""
assert script_c.count(old_next) == 1
script_c = script_c.replace(old_next, """       else:regs[d]=None
       if k not in ('Store',) and form not in ('StoreImm','StoreReg'):regs[11]=_drop(regs[11],(d,))
       pc=nxt""")
old_clob = """        else:nextregs[:6]=[None]*6;nextmem.clear()"""
assert script_c.count(old_clob) == 1
script_c = script_c.replace(old_clob, old_clob + """
        nextregs[11]=_drop(nextregs[11],(0,1,2,3,4,5))""")
old_exit = """         resume,_,save=frames[-1];inval(mem,plus(regs[10],-4096),4096);regs[6:]=save;choices.append((resume,regs,mem,frames[:-1]))"""
assert script_c.count(old_exit) == 1
script_c = script_c.replace(old_exit, """         resume,_,save=frames[-1];inval(mem,plus(regs[10],-4096),4096);regs[6:]=save;regs[11]=_drop(regs[11],(0,1,2,3,4,5));choices.append((resume,regs,mem,frames[:-1]))""")
old_host = """         nextregs[0]=None\n        else:nextregs[:6]=[None]*6;nextmem.clear()"""
assert script_c.count(old_host) == 1
script_c = script_c.replace(old_host, """         nextregs[0]=None;nextregs[11]=_drop(nextregs[11],(0,))\n        else:nextregs[:6]=[None]*6;nextmem.clear()""")
old_entry = "saved=(nxt,guest,tuple(regs[6:]));rr=regs.copy();rr[0]=None;"
assert script_c.count(old_entry) == 1
script_c = script_c.replace(old_entry, "saved=(nxt,guest,tuple(regs[6:]));rr=regs.copy();rr[0]=None;rr[11]=_drop(rr[11],(0,));")
script = script_c
