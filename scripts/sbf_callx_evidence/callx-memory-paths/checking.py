"""Independent raw-ISA path checker. A distinct successful equality branch supplies a
numeric fact for subsequent transfers. Keep the original expressions and all guards."""
from entry import *
old=D
D=E
baseline=prior
source=old/'final/confirmed.jsonl'
ledger=allrows
import verify_alloc as va
from shape_audit import src as scalar,ctx
import certify_all as cert
import prove_origins as po
from concurrent.futures import ProcessPoolExecutor
import itertools
def extend(src):
    fragment='     continue\n    if to!=nxt:return None\n    if f=='
    assert src.count(fragment)==1
    # Numeric division in the formatting helpers changes control flow. Require a
    # nonzero divisor and model the unsigned expression, not a fresh unknown.
    target="    elif k=='Neg':"
    assert src.count(target)==1
    src=src.replace(target,"""    elif k in ('UDiv','URem'):
     a,x,dx=regs[d];b,y,dy=regs[s] if f=='DstSrc' else (i&M,Num(i),frozenset())
     left=shrink(x,w);right=shrink(y,w);cond.append(right!=0)
     calc=z3.UDiv(left,right) if k=='UDiv' else z3.URem(left,right)
     out=None
     if isinstance(b,int) and b% (1<<w)==0:return None
     if isinstance(a,int) and isinstance(b,int):
      result=z3.simplify(calc)
      if z3.is_bv_value(result):out=result.as_long()
     regs[d]=(out,calc,dx|dy)
"""+target)
    return src.replace(fragment,'''      if w==64 and ((k=='Eq' and to!=nxt) or (k=='Ne' and to==nxt)):
       a,x,dx=regs[d];b,y,dy=regs[s] if f=='BranchReg' else (i&M,Num(i&M),frozenset())
       if a is None and type(b) is int:regs[d]=(b,x,dx|dy)
       if f=='BranchReg' and b is None and type(a) is int:regs[s]=(a,y,dx|dy)
'''+fragment)
def compile_checker(script):
    env={};exec(compile(script,'independent-branch-witness','exec'),env)
    return env['check']
extended=extend(va.checked)
prove=compile_checker(extended)
original=va.prove
def enable():
    po.z=D;va.prove=cert.prove=prove;va.ctx={'check':compile_checker(extend(scalar))}
    cert.z=D;cert.Image=Image
    assert todo<=va.wanted
def proposals(n,groups):
    seen=set()
    for g in groups:
        f=D/g/(n+'.json')
        doc=rd(f)
        assert doc['sample']==n and doc['sha256']==manifest[n]['sha256']==fh(assets[n])
        assert doc['previous']==baseline['ledger_sha256']
        assert set(doc['considered'])=={s for m,s in todo if m==n}
        for c in doc['candidates']:
            p=tuple(c['path']);assert p[0]==c['root'] and p[-1]==c['site'] and (n,c['site']) in todo
            assert not set(c)&{'trace','registers','assumed_callback','callback_step','prior_cells','origin'}
            if p not in seen:
                yield g,c
                seen.add(p)
def screen(args):
    n,groups,dest=args
    file=dest/(n+'.json')
    if file.exists():return
    cs=list(proposals(n,groups))
    if cs:im=Image(n)
    stats=Counter();seen=Counter();ok=[];fail=Counter()
    for g,c in sorted(cs,key=lambda x:len(x[1]['path'])):
        site=c['site']
        if seen[site]>=4:continue
        proof=prove(im,c)
        if proof is None:
            fail[site]+=1;continue
        assert im.slot(proof['expression_result'])==c['target']
        if not proof['literal_definitions'] and not proof['image_reads']:continue
        seen[site]+=1;stats[g]+=1
        prev=original(im,c) if not any(im.op[im.ins[x][0]][1] in ("UDiv","URem") for x in c["path"]) else None
        ok.append(dict(group=g,candidate=c,uses_equality=prev is None))
    save(file,dict(sample=n,sha256=fh(assets[n]),previous=baseline['ledger_sha256'],sources={g:fh(D/g/file.name) for g in groups},offered=sorted({c['site'] for g,c in cs}),failed=fail,matches=ok,checker=sha(extended.encode())))
    if cs:print(n,len(cs),len({c['site'] for g,c in cs}),len(seen),sum(r['uses_equality'] for r in ok),dict(stats),flush=True)
if __name__=='__main__':
    out=D/sys.argv[1];out.mkdir(exist_ok=True)
    groups=sys.argv[2:]
    with ProcessPoolExecutor(2) as pool:list(pool.map(screen,[(n,groups,out) for n in names]))
