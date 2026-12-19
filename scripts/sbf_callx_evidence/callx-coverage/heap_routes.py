"""Expand guest paths which initialize allocation cursors, including negated alignment. Enumeration only."""
from guided import *
already={(r['sample'],r['slot']) for r in rd(z/'guided-native/replay.json')['checks'] if r['accepted']}
wanted=todo-already
heapdir=z/'allocation-search'
def cursor_leaf(im):
 result=set()
 for t in im.direct:
  for pc in range(t,min(t+14,len(im.ins)-1)):
   if pc not in im.starts:continue
   if im.ins[pc][0] in (0x85,0x8d,0x95):break
   if im.ins[pc][0]==0x18 and im.ins[pc][4]==0 and im.ins[pc+1][4]==3:
    result.add(t);break
 return result
engineh=srcg.replace('def guided(im,sources,cap,dist,ret):','def heap_walk(im,sources,cap,dist,ret,leaves):').replace('in todo if x==n','in wanted if x==n')
engineh=engineh.replace('if guest!=nxt and (nextmem','if guest not in leaves and guest!=nxt and (nextmem')
engineh=engineh.replace("elif k=='Load':regs[d]=memread(im,mem,plus(regs[s],off),w//8)", """elif k=='Neg':
        regs[d]=(-regs[d])&((1<<w)-1) if type(regs[d]) is int else None
       elif k=='Load':
        adr=plus(regs[s],off)
        if isinstance(adr,int) and not (adr>>32 in (2,3,4) or im.ro(adr,w//8)!=None):break
        regs[d]=memread(im,mem,adr,w//8)""")
engineh=engineh.replace('        inval(mem,addr,width)','''        if isinstance(addr,int) and (addr>>32) not in (2,3,4):break
        inval(mem,addr,width)''')
engineh=engineh.replace('visits[pc]>=9','visits[pc]>=18').replace('hit[pc]<24','hit[pc]<16')
assert 'Neg' in engineh and 'guest not in leaves' in engineh and 'in wanted if x==n' in engineh
exec(compile(engineh,'allocation-search','exec'))
def gather(n):
 dest=heapdir/(n+'.json')
 if dest.exists():return
 im=Image(n);need={s for x,s in wanted if x==n and ledger[n,s]['origin_audit'].get('field_offset')==0}
 leaves=cursor_leaf(im)
 dist=distances(im,need,320);ret=retcost(im)
 # Syntactic roots derived from the calibrated distance to a remaining zero-field site.
 roots=set()
 for pc in dist:
  if dist[pc]>50:continue
  if im.ins[pc][0]==0x18 and im.ins[pc+1][4] in (1,3):roots.add(pc)
  if pc in im.calls and dist[pc]<=19:
   roots.add(im.block(pc))
   if pc+1 in im.starts:roots.add(pc+1)
 early=rd(z/'guided-validation'/(n+'.json'))['hits']
 failed={v['root'] for v in early if (n,v['site']) in wanted}
 roots|=failed
 new=[r for r in roots if r in im.starts and (r in dist or r in failed)]
 fixed=[None]*11;fixed[10]=('f',0)
 batches=[]
 for k,group,limit in [('focused',[p for p in new if p in failed or dist.get(p,99)<=19],850),('nearby',[p for p in new if p not in failed and dist.get(p,99)>19],240)]:
  sources=[(pc,fixed,{},dict(source=k)) for pc in sorted(group,key=lambda p:(p not in failed,dist.get(p,1000),p))]
  raw=heap_walk(im,sources,limit,dist,ret,leaves)
  batches.append(dict(scope=k,**raw))
 save(dest,dict(sample=n,source_ledger=bound['ledger_sha256'],engine_sha256=sha(engineh.encode()),leaf_candidates=sorted(leaves),out=batches))
 print(n,len(roots),len(leaves),sum(r['stats'].get('states',0) for r in batches),sum(len(r['candidates']) for r in batches),len({c['site'] for r in batches for c in r['candidates']}),flush=True)
if __name__=='__main__':
 heapdir.mkdir(exist_ok=True)
 names=sys.argv[1:] or sorted({n for n,s in wanted},key=lambda n:-len([1 for (x,s) in wanted if x==n and ledger[x,s]['origin_audit'].get('field_offset')==0]))
 with concurrent.futures.ProcessPoolExecutor(3) as pool:list(pool.map(gather,names))
