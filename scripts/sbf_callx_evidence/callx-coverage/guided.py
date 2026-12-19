"""New enumeration order only. A lower-bound distance cannot by itself certify any edge or non-reachability."""
from static_walk import *
from signed import signed
import inspect, heapq
prior=z/'run-9a8fee83a1a9/evidence'
bound=rd(prior/'results.json')
assert bound['ledger_sha256']==fh(prior/'confirmed.jsonl')
todo={(v['sample'],v['slot']) for v in lines(prior/'confirmed.jsonl') if v['disposition']=='no_target_or_unreachable_evidence'}
assert len(todo)==4302
targetdir=z/'guided'
# A direct path toward a sink can contain many opaque helpers. Prioritize matched returns as well.
def retcost(im):
 cost={v:0 for v in im.starts if im.ins[v][0]==0x95}
 q=deque(cost)
 while q:
  v=q.popleft()
  for p0 in im.pred.get(v,()):
   if p0 not in cost:
    cost[p0]=cost[v]+1;q.append(p0)
 return cost
def score(v,fr,length,dist,ret):
 best=dist.get(v,16384)
 paid=0
 for resume,owner,held in reversed(fr):
  paid+=ret.get(v,16384)+1
  if paid>best:break
  best=min(best,paid+dist.get(resume,16384));v=resume
 return best*4+length
srcg=signed(runengine)
srcg=srcg.replace('def local(im,sources,cap,dist):','def guided(im,sources,cap,dist,ret):').replace('in left if x==n','in todo if x==n')
srcg=srcg.replace('queue=deque([(seed,first.copy(),initial.copy(),(),(),0)])','serial=itertools.count();queue=[(0,next(serial),seed,first.copy(),initial.copy(),(),(),0)]')
srcg=srcg.replace('pc,regs,mem,frames,prefix,length=queue.popleft()', '_,_,pc,regs,mem,frames,prefix,length=heapq.heappop(queue)')
srcg=srcg.replace('queue.append((v,rr,mm,fr,(*prefix,*run),total))','''priority=score(v,fr,total,dist,ret)
        if priority<65000:heapq.heappush(queue,(priority,next(serial),v,rr,mm,fr,(*prefix,*run),total))''')
srcg=srcg.replace('length>36 and not mem','length>100 and not mem').replace('visits[pc]>=16','visits[pc]>=9').replace('or len(mem)>96','or len(mem)>128')
srcg=srcg.replace('tuple(k[0] for k in frames)','frames').replace('path[-94:]','path[-180:]').replace('hit[pc]<44','hit[pc]<24')
# A recent LDDW in the same block can be useful even when the shortest syntactic continuation
# from this instruction does not include the ultimate site (e.g. a known guest dispatch).
srcg=srcg.replace('if priority<65000:', 'if priority<65000 or (total<120 and len(fr)<4):')
assert 'queue.append(' not in srcg and 'heapq.heappop' in srcg
exec(compile(srcg,'guided-route-search','exec'))
def focus(n):
 dest=targetdir/(n+'.json')
 if dest.exists():return
 im=Image(n);need={s for x,s in todo if x==n};dist=distances(im,need,980);ret=retcost(im)
 tr=[r for r in index.values() if r['sample']==n]
 actual,_=origins(im,dist,tr)
 lit=seeds(im,need,dist)
 # Deduplicate identical root states from two archive records. Keep all seed addresses, even late branches.
 res=[]
 for mode,source,cap in [('from_trace',actual,340),('literal',lit,230)]:
  raw=guided(im,source,cap,dist,ret)
  print(n,mode,len(source),raw['stats'].get('states',0),len(raw['candidates']),raw['elapsed'],flush=True)
  res.append(dict(scope=mode,**raw))
 save(dest,dict(sample=n,source_ledger=bound['ledger_sha256'],engine_sha256=sha(srcg.encode()),out=res))
if __name__=='__main__':
 targetdir.mkdir(exist_ok=True)
 names=sys.argv[1:] or sorted({n for n,s in todo},key=lambda n:-(rd(z/'frontier'/(n+'.json'))['seeds']+rd(z/'static-walk'/(n+'.json'))['roots']))
 with concurrent.futures.ProcessPoolExecutor(3) as pool:list(pool.map(focus,names))
