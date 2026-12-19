from pathlib import Path
here=Path(__file__).resolve().parent
src=here.parent/'callx-initializer-flow'
def patch(filename,reps,name=None):
    text=(src/filename).read_text()
    for before,after in reps:
        assert before in text,before
        text=text.replace(before,after)
    (here/(name or filename)).write_text(text)
base="""from entry import *
old=D
D=E
baseline=prior
source=old/'final/confirmed.jsonl'
ledger=allrows"""
patch('equality.py',[
 ('from initflow import *',base),
 ('    return src.replace(fragment,','''    # Numeric division in the formatting helpers changes control flow. Require a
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
    return src.replace(fragment,'''),
 ('if seen[site]>=2:continue','if seen[site]>=4:continue'),
 ('prev=original(im,c)','prev=original(im,c) if not any(im.op[im.ins[x][0]][1] in ("UDiv","URem") for x in c["path"]) else None'),
 ('uses_equality=prev is None','uses_equality=prev is None'),
 ('with ProcessPoolExecutor(2) as pool:list(pool.map(screen,[(n,groups,out) for n in names]))','with ProcessPoolExecutor(2) as pool:list(pool.map(screen,[(n,groups,out) for n in names]))')
 ],'checking.py')
patch('pinned_batch.py',[
 ('from initflow import *',base),
 ("rd(V/'run-candidate","rd(old/'run-candidate"),
 ("    assert sorted(changes)==['lib/sbf/analysis/SBFCallXPath.cpp','unittests/sbf/SBFRegisterTraceTests.cpp'],changes","    assert changes==rd(D/'approved-sbf-files.json'),changes"),
],"running.py")
patch('certification.py',[
 ('from equality import *','from checking import *'),
 ('from pinned_batch import release','from running import release'),
 ("groups={'continue':'screened','parents':'parent-screen','orders':'order-screen'}","groups={'revisit':'revisit-ok','numeric':'numeric-ok'}"),
 ("history=[(V,","history=[(old,'joint-positive','3033'),(V,"),
 ("[('3020',(277,277,277)),","[('3033',(48,48,48)),('3020',(277,277,277)),"),
 ('equality=item[\'uses_equality\']','extra_scalar=item[\'uses_equality\']'),
 ("equality=sum(h['equality']","extra_scalar=sum(h['extra_scalar']"),
 ("D/'sources.json')==fh(V/", "D/'sources.json')==fh(old/'sources.json')==fh(V/"),
 ("verified==dict(rd(V/", "verified==dict(rd(old/"),
 ("    if cmd=='new':new(label,wid,groups)", """    if cmd=='new':
        g=rd(D/'phases.json')
        visits={(n,r['candidate']['site']) for group in g.values() for n in names for r in rd(D/group/(n+'.json'))['matches']}
        print('independent',len(visits),flush=True)
        new(label,wid,g)
        save(D/'scope.json',dict(groups=g,scalar_union=len(visits),scope=label,worker=wid))""")
 ],'qualify_paths.py')
patch('current_ledger.py',[
 ('from pinned_batch import *','from running import *\nV=old'),
 ("'disposition_at_3020'","'disposition_at_3033'"),
 ("'../callx-origin-chains'","'../callx-initializer-flow'"),
 ("round='initializer-flow'","round='memory-paths'"),
 ('def build(label):','def build(label):')
 ],'account.py')
