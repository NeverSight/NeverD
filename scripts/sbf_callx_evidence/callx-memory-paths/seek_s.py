"""The seek engine with affine shadows and facts on unknown values.

An unknown register value carries a shadow (origin, offset): the slot that
produced the unknown value and a constant added since. Moves copy shadows and
constant additions shift them, so two registers derived from one unknown can
be compared by offset alone. Facts from 64-bit unsigned and equality branches
against constants attach to origins rather than registers. Contradicted branch
sides are pruned. A loop that revisits an origin can prune a feasible path;
that only costs candidates, since every candidate still goes through the
independent checker and native certification."""
from seek import *  # noqa: F401,F403
HELPERS = '''
U64 = (1 << 64) - 1
def _get(facts, o):
    for t in facts:
        if t[0] == o:
            return t[1], t[2], t[3]
    return 0, U64, ()
def _set(facts, o, lo, hi, ex):
    rest = tuple(t for t in facts if t[0] != o)
    if lo == 0 and hi == U64 and not ex:
        return rest
    return tuple(sorted(rest + ((o, lo, hi, tuple(sorted(set(ex))[-8:])),), key=repr))
def _side(k, c, taken, lo, hi, ex):
    eq = (k == 'Eq') == taken if k in ('Eq', 'Ne') else None
    if eq is True:
        return (c, c, ()) if lo <= c <= hi and c not in ex else None
    if eq is False:
        if lo == hi == c:
            return None
        return lo, hi, ex + (c,)
    if k in ('UGt', 'UGe', 'ULt', 'ULe'):
        upper, strict = {'UGt': (True, 1), 'UGe': (True, 0), 'ULt': (False, 1), 'ULe': (False, 0)}[k]
        if not taken:
            upper, strict = (not upper), (1 - strict)
        if upper:
            lo = max(lo, c + strict)
        else:
            hi = min(hi, c - strict) if c - strict >= 0 else -1
        if lo > hi or (lo == hi and lo in ex):
            return None
        return lo, hi, ex
    return lo, hi, ex
def _cmp_same(k, a, b):
    """Truth of (x+a) k (x+b) for small offsets; None when not decidable."""
    if k == 'Eq': return a == b
    if k == 'Ne': return a != b
    if k in ('UGt', 'SGt'): return a > b
    if k in ('UGe', 'SGe'): return a >= b
    if k in ('ULt', 'SLt'): return a < b
    if k in ('ULe', 'SLe'): return a <= b
    return None
def _shw(sh, r, v):
    l = list(sh); l[r] = v; return tuple(l)
'''
src = HELPERS + script
src = src.replace(
    "queue=[(0,next(serial),seed,first.copy(),initial.copy(),(),(),0)]",
    "queue=[(0,next(serial),seed,(list(first)+[(),(None,)*11]) if len(first)==11 else list(first),initial.copy(),(),(),0)]")
# Snapshot shadows before each instruction, and record the slot for fresh origins.
old_loop = "       op,d,s,off,i=word[pc];mn,k,form,w,eff=im.op[op];run.append(pc);nxt=pc+1+(form=='LDDW')"
assert src.count(old_loop) == 1
src = src.replace(old_loop, old_loop + "\n       _pre=regs[12]")
old_branch = """        take=True if k=='Jump' else branch(k,w,regs[d],regs[s] if form=='BranchReg' else i&mask)"""
assert src.count(old_branch) == 1
src = src.replace(old_branch, old_branch + """
        _sd=regs[12][d] if regs[d] is None else None
        _ss=(regs[12][s] if regs[s] is None else None) if form=='BranchReg' else None
        if take is None and k!='Jump' and _sd is not None and _ss is not None and _sd[0]==_ss[0] and abs(_sd[1])<1<<20 and abs(_ss[1])<1<<20:
         _v=_cmp_same(k,_sd[1],_ss[1])
         if _v is not None: take=_v
        _c=(i&mask) if form=='BranchImm' else (regs[s] if form=='BranchReg' and isinstance(regs[s],int) else None)
        _track=k!='Jump' and w==64 and _sd is not None and _c is not None and pc+1+off!=nxt
        if _track:
         _cc=(_c-_sd[1])&mask
         _lo,_hi,_ex=_get(regs[11],_sd[0])
         _t=_side(k,_cc,True,_lo,_hi,_ex) if k in ('Eq','Ne') or _sd[1]==0 else (_lo,_hi,_ex)
         _f=_side(k,_cc,False,_lo,_hi,_ex) if k in ('Eq','Ne') or _sd[1]==0 else (_lo,_hi,_ex)
         if _t is None and _f is None: break
         if take is None and _t is None: take=False
         elif take is None and _f is None: take=True""")
old_succ = """         choices.append((vertex,r2,mem.copy(),frames))
        break"""
assert src.count(old_succ) == 1
src = src.replace(old_succ, """         if _track and (k in ('Eq','Ne') or _sd[1]==0):
          _n=_side(k,_cc,vertex!=nxt,_lo,_hi,_ex)
          if _n is None: continue
          r2[11]=_set(r2[11],_sd[0],*_n)
         choices.append((vertex,r2,mem.copy(),frames))
        break""")
# Shadow update for the destination after each ordinary instruction.
old_next = """       else:regs[d]=None
       pc=nxt"""
assert src.count(old_next) == 1
src = src.replace(old_next, """       else:regs[d]=None
       if k not in ('Store',) and form not in ('StoreImm','StoreReg'):
        if regs[d] is not None:_nw=None
        elif k=='Mov' and form=='DstSrc' and w==64:_nw=_pre[s] if _pre[s] is not None else (pc,0)
        elif k in ('Add','Sub') and form=='DstImm' and w==64 and _pre[d] is not None:_nw=(_pre[d][0],_pre[d][1]+(i if k=='Add' else -i))
        else:_nw=(pc,0)
        regs[12]=_shw(regs[12],d,_nw)
       pc=nxt""")
# Calls clobber r0-r5 (or r0 for runtime syscalls); callee entry keeps r1-r5.
old_host = """         nextregs[0]=None
        else:nextregs[:6]=[None]*6;nextmem.clear()"""
assert src.count(old_host) == 1
src = src.replace(old_host, """         nextregs[0]=None;nextregs[12]=_shw(nextregs[12],0,(pc,0))
        else:nextregs[:6]=[None]*6;nextmem.clear();nextregs[12]=tuple([(pc,0)]+[(pc,r) for r in range(1,6)]+list(nextregs[12][6:]))""")
old_entry = "saved=(nxt,guest,tuple(regs[6:]));rr=regs.copy();rr[0]=None;"
assert src.count(old_entry) == 1
src = src.replace(old_entry, "saved=(nxt,guest,tuple(regs[6:]));rr=regs.copy();rr[0]=None;rr[12]=_shw(rr[12],0,(pc,0));")
old_exit = """         resume,_,save=frames[-1];inval(mem,plus(regs[10],-4096),4096);regs[6:]=save;choices.append((resume,regs,mem,frames[:-1]))"""
assert src.count(old_exit) == 1
src = src.replace(old_exit, """         _r0sh=regs[12][0];resume,_,save=frames[-1];inval(mem,plus(regs[10],-4096),4096);regs[6:]=save;regs[12]=tuple([_r0sh]+[(pc,r) for r in range(1,6)]+list(regs[12][6:]));choices.append((resume,regs,mem,frames[:-1]))""")
script = src
