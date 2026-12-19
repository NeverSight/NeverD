"""Continue through nested formatter invocations using empty incoming state, not a supplied receiver."""
from revisit import *
import concurrent.futures
stage4=approved('revisit-checks')|approved('sibling-match-checks')|{(r['sample'],r['slot']) for r in rd(z/'trace-follow-native/replay.json')['checks'] if r['accepted']}
pending=residue-stage4
assert len(pending)==3604
nestdir=z/'nested-search'
validated=z/'nested-checks'
deep=src2.replace('in residue if x==n','in pending if x==n')
deep=deep.replace('all(f[1]!=guest for f in frames)','sum(f[1]==guest for f in frames)<2')
deep=deep.replace('length>1440','length>2190').replace('<=1460','<=2210').replace('hit[pc]<15','hit[pc]<12').replace('visits[pc]>=22','visits[pc]>=62')
deep=deep.replace('len(mem)>175','len(mem)>215').replace('if len(fr)>2:priority-=18*min(len(fr),9)','if len(fr)>2:priority-=13*min(len(fr),8)')
assert 'in pending if x==n' in deep and 'sum(f[1]==guest' in deep
exec(compile(deep,'nested-search','exec'))
def emission(n,im):
 favored=set();less=set();related=set();rx=set()
 for directory in ('formatter-checks','wide-checks','revisit-checks','match-checks','sibling-match-checks'):
  for r in rd(z/directory/(n+'.json'))['hits']:
   c=r['candidate'];s=c['site']
   if ledger[n,s]['origin_audit'].get('field_offset')!=0:
    favored.add(c['root'])
   else:less.add(c['root'])
 for directory in ('formatter-search','revisit-search','match-search'):
  for b in rd(z/directory/(n+'.json'))['out']:
   for c in b['candidates']:
    if ledger[n,c['site']]['origin_audit'].get('field_offset')!=0:related.add(c['root'])
 for directory in ('static-walk','guided-validation'):
  f=z/directory/(n+'.json')
  if not f.exists():continue
  for c in rd(f)['hits']:
   if not c.get('trace'):related.add(c['path'][0])
 for p in favored|related:
  b=im.block(p);rx.add(b)
  for pc in im.pred[b]:
   if abs(pc-p)<120 and im.ins[pc][0]!=0x95:rx.add(im.block(pc))
 return [(favored,18500),((related|less)-favored,6500),(rx-less-related-favored,2700)]
def nested(n):
 dest=nestdir/(n+'.json')
 if dest.exists():return
 im=Image(n);leaves=cursor_leaf(im);ret=retcost(im)
 need={s for x,s in pending if n==x}
 callbacks=gateway_paths(n,need);gates={s for s,t in callbacks};batches=[]
 starts=emission(n,im)
 dist=distances(im,need,730)
 for pc,d0 in distances(im,gates,370).items():dist[pc]=min(dist.get(pc,1024),d0+52)
 for pc,d0 in distances(im,{p for p in im.starts if im.ins[p][0]==0x8d},100).items():dist.setdefault(pc,d0+175)
 regs=[None]*11;regs[10]=('f',0)
 for i,(seeds0,cap) in enumerate(starts):
  if not seeds0:continue
  roots0=[(pc,regs,{},dict(source='nested'+str(i))) for pc in sorted(seeds0)]
  r=format_walk(im,roots0,cap,dist,ret,leaves,gates)
  # No recorded address pair is a premise. A dynamic edge must be reproved from the full path.
  for pc,guest,pre in r.pop('bridges'):
   for suffix in callbacks.get((pc,guest),[]):
    req=dict(site=suffix[-1],root=pre[0],source='nested_dispatch',target=None,path=pre+suffix)
    pr=prove(im,req)
    if pr:req['target']=im.slot(pr['expression_result']);r['candidates'].append(req)
  batches.append(dict(scope=i,**r))
 save(dest,dict(sample=n,source_ledger=bound['ledger_sha256'],engine_sha256=sha(deep.encode()),out=batches))
 print(n,sum(r['root_count'] for r in batches),sum(r['stats'].get('states',0) for r in batches),sum(len(r['candidates']) for r in batches),len({c['site'] for r in batches for c in r['candidates']}),flush=True)
def verify(n):run_one(n,nestdir,validated,deep,done|stage4)
if __name__=='__main__':
 action=sys.argv[1];assert action in ('walk','test');fn=nested if action=='walk' else verify
 nestdir.mkdir(exist_ok=True);validated.mkdir(exist_ok=True)
 assert fh(worker)==rd('merge.json')['tested_worker']
 names=sys.argv[2:] or sorted({n for n,s in pending},key=lambda n:-(testdir/(n+'.json')).stat().st_size)
 with ProcessPoolExecutor(3 if action=='walk' else 2) as pool:list(pool.map(fn,names))
 assert fh(worker)==rd('merge.json')['tested_worker']
