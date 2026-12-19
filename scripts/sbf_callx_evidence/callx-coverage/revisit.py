"""Expand the still-open siblings of paths whose register operands have already been constructed."""
from format_routes import *
from concurrent.futures import ProcessPoolExecutor
outdir=z/'revisit-search'
testdir=z/'revisit-checks'
done=first|approved('wide-checks')|approved('formatter-checks')|approved('match-checks')
residue=wanted-done
assert len(residue)==3780
src2=fengine.replace('in remaining if x==n and ledger[x,s]["origin_audit"].get("field_offset")!=0','in residue if x==n')
src2=src2.replace('visits[pc]>=13','visits[pc]>=22').replace('hit[pc]<12','hit[pc]<15').replace('len(frames)<15','len(frames)<19')
src2=src2.replace('if k==\'CallX\' and v!=nxt:priority-=90','''if k=='CallX' and v!=nxt:priority-=135
        if len(fr)>2:priority-=18*min(len(fr),9)
        if guest is not None and k in ('Call','CallX') and v==nxt:priority+=110'''.replace("if guest is not None and k in ('Call','CallX')", "if k in ('Call','CallX') and guest is not None"))
src2=src2.replace('if priority<65000 or (total<145 and len(fr)<4):','if priority<65000 or (total<290 and len(fr)<8):')
assert 'residue' in src2 and 'priority-=135' in src2
exec(compile(src2,'siblings','exec'))
def literals(im,open_,dd):
 n=im.n
 favored=set()
 for folder in [wdir,heapdir,fdir,targetdir]:
  for batch in rd(folder/(n+'.json'))['out']:
   for c in batch['candidates']:
    if not c.get('trace'):favored.add(c['root'])
 for folder in ['static-walk','variants-frontier']:
  f=z/folder/(n+'.json')
  if f.exists():
   for c in rd(f)['hits']:
    if not c.get('trace'):favored.add(c['path'][0])
 strong=set();other=set()
 for pc in sorted(im.starts):
  op,d,s,off,i=im.ins[pc]
  if op!=0x18:continue
  v=(i&0xffffffff)|((im.ins[pc+1][4]&0xffffffff)<<32)
  if v>>32!=1:continue
  selected={im.slot(x) for j in (0,8,24,32,40,48,56) if (x:=im.ro(v+j,8))!=None}
  if im.slot(v)!=None:selected.add(im.slot(v))
  selected.discard(None)
  if not selected:continue
  nearest=min(dd.get(t,1024) for t in selected)
  if nearest>128:continue
  if nearest<=25 or dd.get(pc,900)<35:strong.add(im.block(pc))
  elif dd.get(pc,900)<185:other.add(im.block(pc))
 close={im.block(i) for i in favored}|{im.block(pr) for i in favored for pr in im.pred[im.block(i)] if abs(pr-i)<145 and im.ins[pr][0]!=0x95}
 high={v for v in favored if dd.get(v,2000)<265}|{v for v in favored if v in strong}
 return [(high,3500),((strong|close|favored)-high,980),(other-close-favored-strong,320)]
def find(n):
 dest=outdir/(n+'.json')
 if dest.exists():return
 im=Image(n);leaves=cursor_leaf(im);ret=retcost(im)
 need={s for x,s in residue if n==x}
 callbacks=gateway_paths(n,need);gates={s for s,t in callbacks}
 dist=distances(im,need,680)
 choices=literals(im,need,dist)
 for pc,d0 in distances(im,gates,330).items():dist[pc]=min(dist.get(pc,512),d0+60)
 for pc,d0 in distances(im,{i for i in im.starts if im.ins[i][0]==0x8d},95).items():dist.setdefault(pc,d0+210)
 batches=[];count=0;regs=[None]*11;regs[10]=('f',0)
 for i,(starts,cap) in enumerate(choices):
  sources=[(pc,regs,{},dict(source='revisit'+str(i))) for pc in sorted(starts,key=lambda pc:(dist.get(pc,9999),pc))]
  result=format_walk(im,sources,cap,dist,ret,leaves,gates)
  for pc,guest,pre in result.pop('bridges'):
   for suffix in callbacks.get((pc,guest),[]):
    req=dict(site=suffix[-1],root=pre[0],source='matched_sibling',target=None,path=pre+suffix)
    pr=prove(im,req)
    if pr is not None:
     req['target']=im.slot(pr['expression_result']);result['candidates'].append(req);count+=1
  batches.append(dict(scope=i,**result))
 save(dest,dict(sample=n,source_ledger=bound['ledger_sha256'],engine_sha256=sha(src2.encode()),out=batches))
 print(n,sum(r['root_count'] for r in batches),sum(r['stats'].get('states',0) for r in batches),count,len({c['site'] for r in batches for c in r['candidates']}),flush=True)
def evaluate(n):run_one(n,outdir,testdir,src2,done)
if __name__=='__main__':
 action=sys.argv[1];assert action in ('walk','test');fn=find if action=='walk' else evaluate
 outdir.mkdir(exist_ok=True);testdir.mkdir(exist_ok=True)
 assert fh(worker)==rd('merge.json')['tested_worker']
 names=sys.argv[2:] or sorted({n for n,s in residue},key=lambda n:-(fdir/(n+'.json')).stat().st_size)
 with ProcessPoolExecutor(3 if action=='walk' else 2) as pool:list(pool.map(fn,names))
 assert fh(worker)==rd('merge.json')['tested_worker']
