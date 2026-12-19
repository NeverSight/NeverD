"""Look for an alternate legitimate execution of branches with incompatible scalar guards.
The diagnostic uses unsat cores only. The original unmodified check and native worker have
to verify each complete replacement route including its matched calls."""
from format_routes import *
alternates=z/'rejoin-search'
confirm=z/'rejoin-checks'
probe=checked.replace(" slots=c['path'];"," indices={};slots=c['path'];")
probe=probe.replace("cond.append(guard if to!=nxt else z3.Not(guard))","indices[len(cond)]=idx;cond.append(guard if to!=nxt else z3.Not(guard))")
probe=probe.replace('solver.add(*cond);answer=solver.check()', '''solver.set(unsat_core=True)
     for bit,expr in enumerate(cond):solver.assert_and_track(expr,'edge_'+str(bit))
     answer=solver.check()
     if answer==z3.unsat:
      return tuple(sorted((indices[int(str(name)[5:])] for name in solver.unsat_core() if int(str(name)[5:]) in indices),reverse=True))''')
assert 'indices={}' in probe and 'unsat_core()' in probe
diag={};exec(compile(probe,'contradictory-guards','exec'),diag)
why=diag['check']
def detours(im,path,index):
 # Only postdominators in the same frame are eligible for resuming the original suffix.
 v=path[index];jump=im.after[v]
 if len(jump)!=2 or jump[0]==jump[1]:return
 other=next(b for b in jump if b!=path[index+1])
 rejoin={};depth=0
 for at in range(index+1,min(len(path),index+210)):
  pc=path[at];op=im.ins[pc][0]
  if not depth:rejoin.setdefault(pc,at)
  if op in (0x85,0x8d) and at+1<len(path) and path[at+1]!=pc+1:depth+=1
  if op==0x95:
   if depth==0:break
   depth-=1
 queue=deque([(other,())]);visits=Counter();hits=0;steps=0
 while queue and steps<520:
  pc,route=queue.popleft();steps+=1
  if pc in rejoin:
   yield path[:index+1]+list(route)+path[rejoin[pc]:]
   hits+=1
   if hits>=4:break
   continue
  if pc not in im.starts or len(route)>106 or visits[pc]>=3 or pc in route or pc==v:continue
  visits[pc]+=1
  if im.ins[pc][0] in (0x95,0x8d):continue
  for to in im.after[pc]:queue.append((to,(*route,pc)))
def fix(im,c,known,cap):
 path=c['path']
 pool=deque([(path,[])])
 it=0
 while pool and it<cap:
  slots,changed=pool.popleft()
  key=tuple(slots)
  if key in known:continue
  known.add(key);it+=1
  if len(slots)>1700:continue
  req=dict(c,path=slots)
  core=why(im,req)
  if isinstance(core,dict):
   if changed and prove(im,req):return dict(req,replaced=changed),it
   continue
  if not core or len(changed)>=3:continue
  for idx in core:
   for alt in detours(im,slots,idx):
    if tuple(alt) in known:continue
    pool.append((alt,changed+[[idx,slots[idx],slots[idx+1],alt[idx+1]]]))
 return None,it
def rejoin(n):
 dest=alternates/(n+'.json')
 if dest.exists():return
 prior_proved=set()
 for d0 in [z/'allocation-checks',wcheck,fcheck]:
  f=d0/(n+'.json')
  if f.exists():prior_proved.update(c['candidate']['site'] for c in rd(f)['hits'])
 groups=defaultdict(list)
 for src0 in [fdir,wdir,heapdir,targetdir]:
  f=src0/(n+'.json')
  if not f.exists():continue
  for b in rd(f)['out']:
   for c in b['candidates']:
    if 'trace' not in c and c['site'] not in prior_proved and (n,c['site']) in wanted:groups[c['site']].append(c)
 hits=[];attempts=0
 if groups:
  im=Image(n)
  for s,items in sorted(groups.items()):
   known=set()
   for c in sorted(items,key=lambda x:len(x['path'])):
    if len(known)>96:break
    candidate,it=fix(im,c,known,15);attempts+=it
    if candidate:
     hits.append(candidate);break
 save(dest,dict(sample=n,source_ledger=bound['ledger_sha256'],engine_sha256=sha(probe.encode()),examined=len(groups),attempts=attempts,out=[dict(candidates=hits)]))
 if groups:print(n,len(groups),attempts,len(hits),flush=True)
def certify_rejoin(n):run_one(n,alternates,confirm,probe,first)
if __name__=='__main__':
 action=sys.argv[1];assert action in ('walk','test');fn=rejoin if action=='walk' else certify_rejoin
 alternates.mkdir(exist_ok=True);confirm.mkdir(exist_ok=True)
 assert fh(worker)==rd('merge.json')['tested_worker']
 names=sys.argv[2:] or sorted({n for n,s in remaining})
 with ProcessPoolExecutor(2) as pool:list(pool.map(fn,names))
 assert fh(worker)==rd('merge.json')['tested_worker']
