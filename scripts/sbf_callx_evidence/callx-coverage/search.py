"""Enumerate candidate suffixes from indexed branch cutpoints, including argument-only origins."""
from verifier import *
import itertools,time
index=rd(z/'sources.json')['traces']
ns={n for n,s in left}
out=z/'frontier'
engine=(p/'walk-roots.py').read_text().split('def scan(')[0].replace("str(z/'verify-routes.py')","str(p/'verify-routes.py')")
engine=engine.replace('def explore(im,sources,cap):','def explore(im,sources,cap,dist):').replace("if length>520", "if not frames and pc not in dist or length>610")
engine=engine.replace("old=best.get(pc)","key=(pc,guest);old=best.get(key)").replace("best[pc]=dict","best[key]=dict")
engine=engine.replace("if guest!=nxt:choices.append","if guest!=nxt and (mem or any(regs[6:10])):choices.append")
engine=engine.replace('len(frames)<5','len(frames)<9').replace('visits[pc]>=8','visits[pc]>=11')
engine=engine.replace("for v,rr,mm,fr in choices:queue", """for v,rr,mm,fr in sorted(choices,key=lambda t:dist.get(t[0],1200)):
        if not length and provenance.get('alternate') is not None and v!=provenance['alternate']:continue
        queue""")
exec(compile(engine,'suffix','exec'))
def distances(im,need,rad=490):
 dist=dict.fromkeys(need,0);todo=deque(sorted(need))
 while todo:
  pc=todo.popleft()
  if dist[pc]>=rad:continue
  for pr in itertools.chain(im.pred.get(pc,()),im.direct.get(pc,())):
   if pr not in dist:dist[pr]=dist[pc]+1;todo.append(pr)
 return dist
def origins(im,dist,traces,altonly=True):
 bypc=defaultdict(dict);stats=Counter();cache={};signs=defaultdict(set)
 def keyptr(v):
  if v not in cache:
   cache[v]=im.slot(v) is not None or any(im.slot(t) is not None for j in (24,0,32,8,48,56,40,96,64,88,104,80,120,112,72) if (t:=im.ro(v+j,8)) is not None)
  return cache[v]
 for tr in traces:
  data=(z/tr['trace']).read_bytes();assert sha(data)==tr['trace_sha256']
  it=iter(struct.iter_unpack('<12Q',data));r=next(it);memory={};visited=Counter()
  for step,nxt in enumerate(it):
   pc=r[11];op,d,s,off,i=im.ins[pc];mn,k,form,w,eff=im.op[op]
   if k in ('Load','Store'):
    a=(r[d if k=='Store' else s]+off)&mask
    if a>>32 in (2,3):
     if w==64 and not a%8:
      val=nxt[d] if k=='Load' else r[s] if form=='StoreReg' else i&mask
      if val>>32 in (1,2,3):memory[a]=val
      else:memory.pop(a,None)
     else:
      memory.pop(a&~7,None);memory.pop((a+w//8-1)&~7,None)
   elif k in ('Call','Exit','CallX'):
    host=k=='Call' and pc not in im.calls;name=hosts.get(i&0xffffffff) if host else None
    if host and name in (b'sol_memcpy_',b'sol_memmove_',b'sol_memset_') and r[1]+r[3]<=mask:
     lo=r[1];hi=lo+r[3]
     memory={a:v for a,v in memory.items() if not r[3] or a+8<=lo or a>=hi}
    elif host and name==b'sol_memcmp_' and r[4]+4<=mask:
     lo=r[4];hi=lo+4
     memory={a:v for a,v in memory.items() if a+8<=lo or a>=hi}
    elif host and name in (b'sol_log_',b'sol_log_64_',b'sol_log_data',b'sol_log_pubkey',b'sol_log_compute_units_'):pass
    elif host or im.v not in (0,3):memory.clear()
    else:
     hi=r[10] if k=='Exit' else nxt[10]
     memory={a:v for a,v in memory.items() if a>=hi or a+8<=hi-4096}
   elif pc in dist and form in ('BranchImm','BranchReg') and len(set(im.after[pc]))==2:
    other=next(s for s in im.after[pc] if s!=nxt[11])
    if other in dist and len(bypc[pc])<6 and visited[pc,other]<5:
     visited[pc,other]+=1;stats['fork']+=1
     regs=[v if v>>32 in (1,2,3) else None for v in r[:11]]
     if d!=10:regs[d]=None
     elif form=='BranchReg':regs[s]=None
     ptrs=[v for v in regs if v and v>>32 in (2,3)]
     nearby={a:v for a,v in memory.items() if -4096<=a-r[10]<0 or any(-72<=a-y<=240 for y in ptrs)}
     far={v for v in nearby.values() if v>>32 in (2,3)}
     if far:nearby.update((a,v) for a,v in memory.items() if a not in nearby and any(-8<=a-y<=128 for y in far))
     live={a:v for a,v in nearby.items() if v>>32==1 and keyptr(v)}
     keyregs=tuple((i,v) for i,v in enumerate(regs) if v is not None and v>>32==1 and keyptr(v))
     sig=(other,keyregs,tuple(sorted((a-r[10] if a>>32==2 else a,v) for a,v in live.items())))
     if sig in signs[pc]:r=nxt;continue
     signs[pc].add(sig)
     if keyregs or live or (dist[other]<90 and any(regs[:10])):
      cells=sorted(nearby.items(),key=lambda t:(t[0] not in live,min(abs(t[0]-v) for v in ptrs)))[:70]
      req=dict(trace=tr['trace'],trace_sha256=tr['trace_sha256'],step=step,registers=[j for j,x in enumerate(regs) if x is not None],prior_cells=cells,recorded_successor=nxt[11],alternate=other,elf_sha256=tr['elf_sha256'])
      bypc[pc][sig]=(pc,regs,{(a,8):v for a,v in cells},req)
   r=nxt
 seeds=[((dist[sig[0]]+20*j+(0 if sig[1] or sig[2] else 130),j,pc),v) for pc,vs in bypc.items() for j,(sig,v) in enumerate(vs.items())]
 seeds.sort(key=lambda x:x[0]);return [v for k,v in seeds],stats
def qualify(im,candidates):
 stats=Counter();good={};last=None
 for req in sorted(candidates,key=lambda t:len(t['path'])):
  if req['site'] in good:continue
  if req['trace']!=last:last=req['trace'];data=(z/last).read_bytes();assert sha(data)==req['trace_sha256']
  assert req['path'][1]==req['alternate']
  if (pf:=check(im,req)) is not None:
   good[req['site']]=dict(site=req['site'],target=req['target'],path=req['path'],independent=pf,mode='frozen');continue
  pf=check(im,req,data)
  if not pf:stats['unsatisfied']+=1;continue
  req['prior_cells']=[(a,v) for a,v in req['prior_cells'] if a in pf['projected_inputs']]
  for kind in ('registers','prior_cells'):
   for value in req[kind][:]:
    if kind=='registers' and len(req[kind])==1:break
    alt=dict(req);alt[kind]=[v for v in req[kind] if v!=value]
    if check(im,alt,data):req=alt
  proof=[observe(im,data,req['step'],a) for a,v in req['prior_cells']]
  if not all(pf0 and pf0['value']==v for pf0,(a,v) in zip(proof,req['prior_cells'])):stats['failed_memory']+=1;continue
  pf=check(im,req,data)
  if not pf:stats['input_minimization']+=1;continue
  assert im.slot(pf['expression_result'])==req['target']
  good[req['site']]=dict(req,independent=pf,proof=proof,mode='projection')
 return list(good.values()),stats
def process(n):
 im=Image(n);need={s for x,s in left if x==n};dist=distances(im,need)
 traces=[tr for tr in index.values() if tr['sample']==n]
 seeds,ctr=origins(im,dist,traces)
 raw=explore(im,seeds[:1250],680,dist) if seeds else dict(candidates=[],stats={})
 hits,stats=qualify(im,raw['candidates'])
 save(out/(n+'.json'),dict(sample=n,seeds=len(seeds),selected=min(len(seeds),1250),trace_count=len(traces),cuts=ctr,stats=stats,states=raw['stats'],candidates=len(raw['candidates']),hits=hits))
 print(n,len(seeds),len(raw['candidates']),len(hits),stats,flush=True)
if __name__=='__main__':
 names=sys.argv[1:] or [n for n in sorted(ns,key=lambda x:(x=='phoenix',x)) if not (out/(n+'.json')).exists()]
 with concurrent.futures.ProcessPoolExecutor(2) as pool:list(pool.map(process,names))
