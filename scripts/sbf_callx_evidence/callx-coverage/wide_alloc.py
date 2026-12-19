"""Take caller blocks and constructor call returns as well as nearby LDDW seeds. Never seed an object value."""
from verify_alloc import *
from functools import partial
from collections import defaultdict
from pathlib import Path
def approved(folder):
 return {(f.stem,h['candidate']['site']) for f in (z/folder).glob('*.json') for h in rd(f)['hits']}
first=approved('allocation-checks')
assert len(first)==293 and not first&already
remaining=wanted-first
wsrc=engineh.replace('in wanted if x==n','in remaining if x==n').replace('length>100 and not mem','length>220 and not mem').replace('length>970','length>1440').replace('<=990','<=1460')
wsrc=wsrc.replace('len(frames)<10','len(frames)<15').replace('hit[pc]<16','hit[pc]<12')
exec(compile(wsrc,'wider-heap-routes','exec'))
wdir=z/'wide-allocation'
wcheck=z/'wide-checks'
def wider(n):
 dest=wdir/(n+'.json')
 if dest.exists():return
 im=Image(n);leaves=cursor_leaf(im)
 need={s for x,s in remaining if x==n and ledger[n,s]['origin_audit'].get('field_offset')==0}
 dist=distances(im,need,340);ret=retcost(im)
 selected=defaultdict(set);roots=set();raw=[]
 lit=set()
 for pc,d0 in dist.items():
  op,d,s,off,i=im.ins[pc]
  if op==0x18 and im.ins[pc+1][4] in (1,3):lit.add(pc)
  if pc in im.calls and d0<=48:
   selected[0].add(im.block(pc));selected[0].add(pc)
   if pc in im.starts and pc+1 in im.starts:selected[0].add(pc+1)
  if d0<=75 and pc in im.entries:selected[0].add(pc)
 for pc in lit:
  near=dist[pc]
  if near<=90:
   selected[0 if near<36 else 1].add(pc);selected[1].add(im.block(pc))
  elif near<=170:selected[2].add(pc)
  elif near<=300 and im.slot((im.ins[pc][4]&0xffffffff)+(1<<32)) is None:selected[2].add(im.block(pc))
 for pc in list(selected[0]):
  b=im.block(pc)
  for prev0 in im.pred.get(b,()):
   if abs(prev0-pc)<115:selected[1].add(im.block(prev0))
 fixed=[None]*11;fixed[10]=('f',0)
 for k,budget in enumerate((1200,500,165)):
  starts=sorted((selected[k]-roots)&im.starts,key=lambda i:(dist.get(i,1000),i))
  roots.update(starts)
  sources=[(pc,fixed,{},dict(source='wide'+str(k))) for pc in starts]
  if not need:continue
  batch=heap_walk(im,sources,budget,dist,ret,leaves)
  raw.append(dict(scope=k,**batch))
 save(dest,dict(sample=n,source_ledger=bound['ledger_sha256'],engine_sha256=sha(wsrc.encode()),out=raw))
 print(n,len(roots),len(need),sum(r['stats'].get('states',0) for r in raw),sum(len(r['candidates']) for r in raw),len({c['site'] for r in raw for c in r['candidates']}),flush=True)
def validate(n):run_one(n,wdir,wcheck,wsrc,first)
if __name__=='__main__':
 action=sys.argv[1];assert action in ('walk','test');fn=wider if action=='walk' else validate
 wdir.mkdir(exist_ok=True);wcheck.mkdir(exist_ok=True)
 assert fh(worker)==rd('merge.json')['tested_worker']
 names=sys.argv[2:] or sorted({n for n,s in remaining},key=lambda n:(-sum(1 for k in remaining if k[0]==n and ledger[k]['origin_audit'].get('field_offset')==0),n))
 with ProcessPoolExecutor(3 if action=='walk' else 2) as pool:list(pool.map(fn,names))
 assert fh(worker)==rd('merge.json')['tested_worker']
