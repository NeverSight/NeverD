"""Discover routes via existing literal callback operands; no pre-fitting of the target register or receiver."""
from wide_alloc import *
from bisect import bisect_left
fdir=z/'formatter-search'
fcheck=z/'formatter-checks'
# Search for the transfer whose construction was previously unknown, then continue with the actual guest.
# The dispatcher's guided distance is a queue heuristic, never a proof edge.
fengine=wsrc.replace('in remaining if x==n','in remaining if x==n and ledger[x,s]["origin_audit"].get("field_offset")!=0')
fengine=fengine.replace('def heap_walk(im,sources,cap,dist,ret,leaves):','def format_walk(im,sources,cap,dist,ret,leaves,gateways):')
fengine=fengine.replace('best={};hit=Counter()', 'best={};bridges={};hit=Counter()')
fengine=fengine.replace("        if k=='CallX' and pc in need and guest is not None:", """        if k=='CallX' and pc in gateways and guest is not None:
          bridge=(pc,guest,seed)
          if bridge not in bridges:bridges[bridge]=list((*prefix,*run))
        if k=='CallX' and pc in need and guest is not None:""")
fengine=fengine.replace('candidates=list(best.values())','candidates=list(best.values()),bridges=[[at,dest,path] for (at,dest,_),path in bridges.items()]')
fengine=fengine.replace('if priority<65000 or (total<120 and len(fr)<4):','''if k=='CallX' and v!=nxt:priority-=90
        if priority<65000 or (total<145 and len(fr)<4):''')
fengine=fengine.replace('visits[pc]>=18','visits[pc]>=13').replace('len(mem)>128','len(mem)>175')
exec(compile(fengine,'formatter-search','exec'))
def gateway_paths(n,need):
 path=z/'callbacks'/(n+'.json');routes=defaultdict(list)
 if not path.exists():return routes
 obj=rd(path)
 assert obj['sample']==n
 for c in obj['approved']:
  s=c['site']
  if s not in need:continue
  cut=c['callback_step'];route=c['path'];assert route[-1]==s
  routes[route[cut],route[cut+1]].append(route[cut+1:])
 return routes
def seeds_for(im,need,dist,portals):
 out=defaultdict(set);marked=set()
 for pc in sorted(im.starts):
  op,d,s,off,imm=im.ins[pc]
  if op!=0x18:continue
  v=((im.ins[pc+1][4]&0xffffffff)<<32)|(imm&0xffffffff)
  raw=im.slot(v)
  origins=[v]
  if raw is None:
   for pos in (0,8,24,32,40,48,56):
    t=im.ro(v+pos,8)
    if t is not None:origins.append(t)
  dest={t for val in origins if (t:=im.slot(val)) is not None}
  if not dest:continue
  reach=dest&dist.keys()
  if not (dest&portals or reach or dist.get(pc,1500)<40):continue
  tier=0 if dest&portals or dist.get(pc,1500)<40 else 1 if any(dist[t]<=60 for t in reach) or dist.get(pc,1500)<=120 else 2
  b=im.block(pc);out[tier].add(pc);out[tier].add(b);marked.add(b)
  if tier==2:continue
  # Include the dominating frame setup. Unknown incoming arguments remain unknown.
  pool=[b];prior={b}
  while pool and len(prior)<8:
   b=pool.pop()
   for v in im.pred[b]:
    if abs(v-pc)>145 or im.ins[v][0] in (0x8d,0x95):continue
    a=im.block(v)
    if a in prior:continue
    prior.add(a)
    if im.ins[v][0]!=0x85 or v in im.calls:pool.append(a)
    if any(im.ins[j][0] in (0x18,0x7b) or im.ins[j][0]==0xbf and im.ins[j][2]==10 for j in range(a,v) if j in im.starts):out[1].add(a)
 return out
def seek(n):
 dest=fdir/(n+'.json')
 if dest.exists():return
 im=Image(n);leaves=cursor_leaf(im);ret=retcost(im)
 need={s for x,s in remaining if x==n and ledger[n,s]['origin_audit'].get('field_offset')!=0}
 callbacks=gateway_paths(n,need);gates={s for s,t in callbacks};portals={t for s,t in callbacks}
 direct=distances(im,need,460);dist=direct.copy()
 for p,d0 in distances(im,gates,400).items():dist[p]=min(dist.get(p,2000),d0+38)
 # Give the queue a way to reach a proven dispatch prior to an unseen callee.
 for pc,d0 in distances(im,{p for p in im.starts if im.ins[p][0]==0x8d},115).items():
  dist.setdefault(pc,d0+175)
 seeds=seeds_for(im,need,direct,portals)
 regs=[None]*11;regs[10]=('f',0);batches=[];done=set();extra=0;bridges=0
 for tier,limit in enumerate([1180,400,125]):
  starts=sorted(seeds[tier]-done,key=lambda i:(dist.get(i,1000),i))
  done.update(starts)
  sources=[(pc,regs,{},dict(source='literal_or_immutable_table')) for pc in starts]
  run=format_walk(im,sources,limit,dist,ret,leaves,gates)
  # Extend an actual dispatcher edge only; test the *entire* joined path independently.
  for pc,guest,pre in run.pop('bridges'):
   bridges+=1
   for suffix in callbacks.get((pc,guest),[]):
    req=dict(site=suffix[-1],root=pre[0],source='matched_dispatch',target=None,path=pre+suffix)
    pr=prove(im,req)
    if pr is None:continue
    req['target']=im.slot(pr['expression_result']);run['candidates'].append(req);extra+=1
  batches.append(dict(scope=tier,**run))
 save(dest,dict(sample=n,source_ledger=bound['ledger_sha256'],engine_sha256=sha(fengine.encode()),joined=extra,bridges=bridges,out=batches))
 print(n,len(done),sum(r['stats'].get('states',0) for r in batches),bridges,extra,len({c['site'] for r in batches for c in r['candidates']}),flush=True)
def certify(n):run_one(n,fdir,fcheck,fengine,first)
if __name__=='__main__':
 action=sys.argv[1];assert action in ('walk','test');fn=seek if action=='walk' else certify
 fdir.mkdir(exist_ok=True);fcheck.mkdir(exist_ok=True)
 assert fh(worker)==rd('merge.json')['tested_worker']
 names=sys.argv[2:] or sorted({n for n,s in remaining},key=lambda n:(-len([1 for (x,s) in remaining if x==n]),n))
 with ProcessPoolExecutor(2) as pool:list(pool.map(fn,names))
 assert fh(worker)==rd('merge.json')['tested_worker']
