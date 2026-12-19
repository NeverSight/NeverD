"""Schedule nested initializer and return paths from real instructions. No injected values."""
from before import *
from sample import near,memdefs
import nested_search as ns
from verify_alloc import checked,prove,test_candidate,cursor_leaf
import prove_origins as po,certify_all as cert
import time,inspect,itertools,functools
from concurrent.futures import ProcessPoolExecutor
po.z=V
script=ns.deep.replace("if length>2190 or (length>220 and not mem and not any(isinstance(v,int) and v>>32==1 for v in regs)):continue","if length>3700:continue")
script=script.replace('length>2190','length>3700').replace('<=2210','<=3710').replace('len(mem)>215','len(mem)>235').replace('visits[pc]>=62','visits[pc]>=37')
script=script.replace('meta={pc:(im.op[word[pc][0]],im.after[pc]) for pc in starts}', '').replace('(mn,k,form,w,eff),succ=meta[pc]','mn,k,form,w,eff=im.op[op]')
script=script.replace('hit[pc]<12','hit[pc]<20').replace('key=(pc,guest,tuple','key=(pc,guest,seed,tuple')
script=script.replace('if guest not in leaves and guest!=nxt and (nextmem or any(isinstance(x,int) and x>>32==1 for x in nextregs)):',"if guest!=nxt and (guest is None or (opaque and guest not in leaves)):")
script=script.replace("       if k in ('Call','CallX'):", """       if record and (k in ('Call','CallX','Exit') or len(im.after[pc])>1):
        print(pc,k,len(frames),regs[:5],len(mem),exp,flush=True)
       if k in ('Call','CallX'):""")
script=script.replace("if form=='BranchReg' and d==s and k!='Set':", """if form=='BranchReg' and isinstance(regs[d],tuple) and isinstance(regs[s],tuple) and w==64 and k!='Set' and max(abs(regs[d][1]),abs(regs[s][1]))<900000:
         take=branch(k,w,(2<<32)+regs[d][1],(2<<32)+regs[s][1])
        if form=='BranchImm' and isinstance(regs[d],tuple) and w==64 and k in ('Eq','Ne') and not i and abs(regs[d][1])<900000:take=k=='Ne'
        if form=='BranchReg' and d==s and k!='Set':""")
script=script.replace("        priority=score(v,fr,total,dist,ret)", """        gap=score(v,fr,0,dist,ret)
        bonus=0
        if mm.get((3<<32,8)) is not None:bonus+=55
        if len(fr)<len(frames):bonus+=60
        if k=='Eq' and form=='BranchImm' and i==0 and v!=nxt:bonus+=16
        if k in ('Call','CallX') and v==nxt and guest!=None:bonus-=650
        priority=gap+total//6-bonus""")
script=script.replace('if priority<65000 or (total<290 and len(fr)<8):',"""if gap<65000 or (total<670 and len(fr)<10):""")
script=script.replace('for seed,first,initial,provenance in sources:', 'for seed,first,initial,provenance in sources:\n    if hit["states"]>=limit:break')
script=script.replace("if k=='CallX' and pc in need and guest is not None:", """if k=='CallX' and pc in need and guest is not None:""")
def engine(need,record=False,opaque=False,limit=95000,policy=script):
 env=dict(vars(ns),pending=need,record=record,opaque=opaque,limit=limit)
 exec(compile(policy,'call-chains','exec'),env)
 return env['format_walk']
def walk(im,rs,scope,need,cap,limit=95000,record=False,opaque=False,policy=script):
 if not rs or not need:return dict(candidates=[],stats={})
 goals={s for n,s in need if n==im.n}
 dist=ns.distances(im,goals,1700)
 entry=[(pc,[None]*10+[('f',0)],{},dict(source=scope)) for pc in rs]
 return engine(need,record,opaque,limit,policy)(im,entry,cap,dist,ns.retcost(im),cursor_leaf(im),set())
def verify(im,cands,dest):
 hits=[];bad=[];counts=Counter();leaves=cursor_leaf(im);seen=set();claimed=set()
 for c in sorted(cands,key=lambda c:(c['site'],len(c['path']))):
    key=tuple(c['path']);s=c['site']
    if key in seen or s in claimed:continue
    seen.add(key)
    assert (im.n,s) in todo
    c['path']=list(c['path'])
    status,r=test_candidate(im,c,leaves,dest)
    counts[status]+=1
    if status=='passed':
        claimed.add(s);hits.append(r)
    elif r:bad.append(dict(reason=status,**r))
 return dict(sample=im.n,hits=hits,counts=counts,issues=bad,worker=worker_sha,previous=fh(source),checker=sha(checked.encode()))
def ordered(im,goals):
 aliases=near(im,memdefs(im),225,True)
 d=near(im,goals,160)
 ways={}
 def save0(pc,prio):
    if pc in im.starts:ways[pc]=min(prio,ways.get(pc,1000000))
 for pc,cost in d.items():
    op,a,b,o,i=im.ins[pc];t=im.calls.get(pc)
    if t!=None and t in aliases:
        block=im.block(pc)
        if cost<95:
            save0(block,cost*2+aliases[t]//8)
            if cost<49:save0(pc,cost*2+20)
            for prev in im.pred[block]:
                if im.ins[prev][0] not in (0x85,0x8d,0x95) and abs(prev-pc)<65:
                    save0(im.block(prev),cost*2+35)
    if op==0x18 and im.ins[pc+1][4] in (1,3):
        save0(pc,cost+4);save0(im.block(pc),cost+10)
 return sorted(ways,key=lambda k:(ways[k],k))
def run(n,stage='chain',dbg=None):
 start0=time.monotonic();target=V/stage/(n+'.json')
 if target.exists() and not dbg:return
 assert fh(assets[n])==manifest[n]['sha256']
 im=Image(n);goals={s for x,s in both if x==n}
 if not goals:goals={s for x,s in todo if x==n}
 roots=ordered(im,goals)
 if dbg:
    pc,last=dbg;print(n,'roots',len(roots),roots.index(pc) if pc in roots else '-',flush=True)
    roots=[pc];s=walk(im,roots,'probe',{(n,last)},325,record=True);print(s['stats'],[c['site'] for c in s['candidates']])
    res=verify(im,s['candidates'],V);print(res['counts']);save(V/'probe-proof.json',res)
    if s['candidates']:save(V/'probe.json',s)
    return
 cs=[];stats=[];need={(n,s) for s in goals}
 for ix,(rs,budget,maxall) in enumerate(((roots[:40],2100,62000),(roots[40:135],540,46000),(roots[135:],180,36000))):
    r=walk(im,rs,stage+str(ix),need,budget,maxall)
    cs+=r.pop('candidates');stats.append(r['stats'])
 record=verify(im,cs,target.parent)
 save(target,dict(record,engine=sha(script.encode()),roots=roots,stats=stats,candidates=cs))
 print(n,len(goals),len(roots),sum(r.get('states',0) for r in stats),len(cs),len({c['site'] for c in cs}),dict(record['counts']),round(time.monotonic()-start0,2),flush=True)
def launch(stage,fun,items,jobs=2):
 identity();(V/stage).mkdir(exist_ok=True)
 if jobs==1:
    for n in items:fun(n)
 else:
    with ProcessPoolExecutor(jobs) as pool:list(pool.map(fun,items))
 identity()
if __name__=='__main__':
 if sys.argv[1]=='probe':run(sys.argv[2],dbg=tuple(map(int,sys.argv[3:])))
 else:launch('chain',run,sys.argv[2:] or names)
