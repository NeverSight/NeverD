"""Schedule paths at control choices not taken by the already tested paths.
The producing prefix has to replay exactly. State is not a premise of verification."""
from initializers import *
split=eq[:eq.index('        if not length and provenance')]
split=split.replace('def format_walk','def split_walk').replace('best={};bridges={}', 'splits={};best={};bridges={}')
split=split.replace("if guest!=nxt and (guest is None or (opaque and guest not in leaves)):",'if guest!=nxt:')
split=split.replace('visits[pc]>=22','visits[pc]>=90')
split+="""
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
expand=eq.replace('for seed,first,initial,provenance in sources:',"""shared=Counter()
 for forkpc,first,initial,stack,pre,source in sources:
    seed=pre[0];provenance=dict(source='actual_prefix_'+source,split=len(pre))""")
expand=expand.replace('seed,first.copy(),initial.copy(),(),(),0','forkpc,first.copy(),initial.copy(),stack,pre,len(pre)')
expand=expand.replace('if vk in seen or visits[pc]>=22:continue','if vk in seen or visits[pc]>=30 or shared[vk]>=2:continue\n      shared[vk]+=1')
expand=expand.replace('priority=gap//2+total//8-bonus','priority=gap//3+(total-len(pre))//5-bonus')
expand=expand.replace('hit[pc]<9','hit[pc]<5')
def visit(n):
    f=D/'frontier'/(n+'.json')
    if f.exists():return
    start0=time.monotonic();im=Image(n)
    assert fh(assets[n])==manifest[n]['sha256']
    allsites={s for x,s in todo if x==n}
    previous=[r['candidate'] for g in ('screened','parent-screen','order-screen') for r in rd(D/g/f.name)['matches']]
    done={r['site'] for r in previous}
    need={(n,s) for s in allsites-done}
    paths=sorted(set([tuple(c['path']) for c in previous]+[p for p,target in origins(n)]),key=lambda p:(p not in [tuple(c['path']) for c in previous],len(p),p))
    dist=ns.distances(im,allsites-done,1300)
    leaves=cursor_leaf(im);ret=ns.retcost(im)
    gates={pc for pc,d in dist.items() if pc in im.entries and d<180}
    env=dict(vars(ns),pending=need,record=False,opaque=True,limit=200000)
    exec(compile(split+'\n'+expand,'matched-prefix-forks','exec'),env)
    seeds=[(p[0],[None]*10+[('f',0)],{},dict(seq=p)) for p in paths]
    variants,counts=env['split_walk'](im,seeds,6400,dist,ret,leaves,gates)
    buckets=defaultdict(list);seen=Counter()
    for v in variants:
        pc,rr,mm,fr,pre,kind=v
        k=(pc,pre[-1],kind);seen[k]+=1
        b=0 if kind=='resume' else 1 if ns.score(pc,fr,0,dist,ret)<65000 else 2
        if seen[k]<=10:buckets[b].append((seen[k],v))
    stats=[];cs=[];found=set()
    for idx,cap,total in [(0,3900,29000),(1,600,43000),(2,130,12000)]:
        choices=[v for _,v in sorted(buckets[idx],key=lambda p:p[0])]
        r=env['format_walk'](im,choices,cap,dist,ret,leaves,gates)
        for c in r['candidates']:
            if c['path'] not in found:
                found.add(c['path']);cs.append(c)
        stats.append(r['stats'])
    save(f,dict(sample=n,sha256=fh(assets[n]),previous=baseline['ledger_sha256'],considered=sorted(allsites),prefixes=len(paths),forks=len(variants),counts=counts,engine=sha((split+expand).encode()),stats=stats,candidates=cs))
    print(n,len(paths),len(variants),sum(r.get('states',0) for r in stats),len(cs),len({c['site'] for c in cs}),round(time.monotonic()-start0,1),flush=True)
if __name__=='__main__':
    (D/'frontier').mkdir(exist_ok=True)
    with ProcessPoolExecutor(2) as pool:list(pool.map(visit,sys.argv[1:] or names))
