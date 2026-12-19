"""Explore alternate arms and matched guest continuations from recomputed path states.
The prefix only schedules choices. Native and solver checks do not see any of these states."""
from routes import *
import nested_search as ns
import time,itertools
from concurrent.futures import ProcessPoolExecutor
from verify_alloc import test_candidate,checked
from nested_search import deep,distances,retcost,cursor_leaf,score
search=W/'fork-search'
cert=W/'fork-checks'
def generate():
 s=deep[:deep.index('        if not length and provenance')]
 s=s.replace('def format_walk','def split_walk').replace('best={};bridges={}', 'splits={};best={};bridges={}').replace('length>220 and','False and')
 s=s.replace("if guest not in leaves and guest!=nxt and (nextmem or any(isinstance(x,int) and x>>32==1 for x in nextregs)):",'if guest!=nxt:')
 s=s.replace('if k==\'CallX\' and pc in need','if False')
 s+="""
        seq=provenance['seq'];path=(*prefix,*run)
        if seq[:total]!=path:continue
        if total<len(seq) and seq[total]==v:
         heapq.heappush(queue,(0,next(serial),v,rr,mm,fr,path,total));continue
        if k in ('Call','CallX') and v==nxt:continue
        if total==len(seq):hit['completed']+=1
        if not mm and not any(isinstance(x,int) and x>>32==1 for x in rr) and not fr:continue
        if v not in starts:continue
        delta=score(v,fr,0,dist,ret)
        kind='resume' if total==len(seq) else 'expand' if k in ('Call','CallX') else 'branch'
        key=(v,tuple(rr),frozenset(mm.items()),fr)
        rank=(kind!='resume',delta,total)
        if key not in splits or rank<splits[key][0]:splits[key]=(rank,(v,rr,mm,fr,path,kind))
 return [v[1] for v in sorted(splits.values(),key=lambda q:q[0])],dict(hit)
"""
 t=deep.replace('for seed,first,initial,provenance in sources:',"""seen_all=Counter()
 for forkpc,first,initial,stack,pre,source in sources:
    seed=pre[0];provenance=dict(source='fork_'+source,cut=len(pre))""")
 t=t.replace('seed,first.copy(),initial.copy(),(),(),0','forkpc,first.copy(),initial.copy(),stack,pre,len(pre)')
 t=t.replace('if vk in seen or visits[pc]>=62:continue','if vk in seen or visits[pc]>=40 or seen_all[vk]>=2:continue\n      seen_all[vk]+=1')
 t=t.replace('hit[pc]<12','hit[pc]<16')
 t=t.replace('length>220 and not mem','length>220 and not frames and not mem')
 t=t.replace('exp<cap:',"exp<cap and hit['states']<195000:")
 t=t.replace('if guest not in leaves and guest!=nxt and (nextmem or', 'if guest not in leaves and guest!=nxt and (frames or nextmem or')
 return s+'\n'+t
code=generate();env=dict(vars(ns),pending=pending);exec(compile(code,'recompute-prefix','exec'),env)
def explore(n):
 dest=search/(n+'.json')
 if dest.exists():return
 ps=references(n);rows=[];start=time.monotonic()
 if ps:
  im=Image(n);need={s for x,s in pending if x==n}
  ret=retcost(im);leaves=cursor_leaf(im);dist=distances(im,need,950)
  for pc,v in distances(im,{s for s in im.starts if im.ins[s][0]==0x8d},190).items():dist.setdefault(pc,v+115)
  regs=[None]*10+[('f',0)]
  forks,stats=env['split_walk'](im,[(p[0],regs,{},dict(seq=p)) for p in ps],3000,dist,ret,leaves,set())
  buckets=defaultdict(list)
  for fork in forks:
   v,rr,mm,fr,pre,kind=fork
   if kind=='resume':buckets[0].append(fork)
   elif score(v,fr,0,dist,ret)<65000:buckets[1].append(fork)
   else:buckets[2].append(fork)
  for i,cap in enumerate((3700,720,145)):
   seeds=buckets[i][:500]
   if seeds:rows.append(env['format_walk'](im,seeds,cap,dist,ret,leaves,set()))
 else:stats={};forks=[]
 cand=[c for r in rows for c in r['candidates']]
 counts=Counter(c['site'] for c in cand)
 save(dest,dict(sample=n,previous=fh(ledger_path),engine=sha(code.encode()),prefix_count=len(ps),stats=stats,forks=len(forks),out=rows))
 print(n,len(ps),stats.get('completed',0),len(forks),sum(r['stats']['states'] for r in rows),len(cand),len(counts),round(time.monotonic()-start,2),flush=True)
def verify(n,srcdir=search,outdir=cert,skip=set()):
 src=srcdir/(n+'.json');dest=outdir/src.name
 if dest.exists() or not src.exists():return
 doc=rd(src);assert doc['previous']==fh(ledger_path) and doc['sample']==n
 hits=[];negative=[];stats=Counter();todo=defaultdict(list)
 for row in doc['out']:
  for c in row['candidates']:
   assert (n,c['site']) in pending
   if (n,c['site']) not in skip:todo[c['site']].append(c)
 if todo:
  im=Image(n);leaves=cursor_leaf(im);assert fh(assets[n])==manifest[n]['sha256']
  for site,cs in sorted(todo.items()):
   seen=set()
   for c in sorted(cs,key=lambda c:len(c['path'])):
    p=tuple(c['path'])
    if p in seen:continue
    seen.add(p)
    outcome,res=test_candidate(im,c,leaves,outdir);stats[outcome]+=1
    if outcome=='passed':
     hits.append(res);break
    if res:negative.append(dict(reason=outcome,**res))
 save(dest,dict(sample=n,worker_sha256=summary['worker_sha256'],source_sha256=fh(src),checker_sha256=sha(checked.encode()),stats=stats,hits=hits,negative=negative))
 if todo:print(n,len(todo),dict(stats),flush=True)
def batch(fun,names,jobs=2):
 assert fh(worker)==summary['worker_sha256']
 if jobs==1:
  for n in names:fun(n)
 else:
  with ProcessPoolExecutor(jobs) as pool:list(pool.map(fun,names))
 assert fh(worker)==summary['worker_sha256']
if __name__=='__main__':
 action=sys.argv[1];names=sys.argv[2:] or sorted(programs,key=lambda n:(-len(references(n)),n))
 search.mkdir(exist_ok=True);cert.mkdir(exist_ok=True)
 batch(dict(walk=explore,test=verify)[action],names,1 if len(names)<3 else (3 if action=='walk' else 2))
