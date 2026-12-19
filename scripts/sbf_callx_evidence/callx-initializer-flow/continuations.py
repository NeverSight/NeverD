"""Reconstruct static prefixes from the pinned verification index. Continue execution
through the final indirect call and its matching return, without seeding any value.
A search schedule alone never certifies a target."""
from initflow import *
from ancestry import policy
from chains import ns,engine,cursor_leaf,ProcessPoolExecutor
import time,itertools
def origins(n):
    for base,folder in [(V,'candidate-positive'),(W,'synced-rechecks'),(Z,'final-rechecks')]:
        ix=base/folder/(n+'.json')
        if not ix.is_file():continue
        data=rd(ix)
        assert data['sample']==n and data['manifest']==manifest[n]['sha256']
        for row in data['items']:
            if row['mode']!='static':continue
            f=base/row['source']
            assert fh(f)==row['source_hash']
            for item in rd(f)['hits']:
                c=item.get('candidate',item)
                if c['site']!=row['slot'] or c['target']!=row['target']:continue
                seq=tuple(c['path'])
                if sha(json.dumps(seq).encode())!=row['path_hash']:continue
                assert c['root']==seq[0] and seq[-1]==row['slot'] and (n,seq[-1]) not in todo
                yield seq,c['target']
                break
            else:raise AssertionError((n,row['source'],row['slot']))

source_code=policy.replace('for seed,first,initial,provenance in sources:', '''for seed,first,initial,provenance in sources:
    forced=provenance['prefix'];fork=provenance['fork']
    provenance=dict(source='return_continuation',prior_end=forced[-2],fork_at=fork)''')
source_code=source_code.replace('if not length and provenance.get', '''if total<=fork and v!=forced[total]:continue
        if total==fork+1 and fork+1<len(forced) and v==forced[total]:continue
        if total==len(forced)-1:hit['completed']+=1
        if not length and provenance.get''')
source_code=source_code.replace('visits[pc]>=37','visits[pc]>=48').replace('if gap<65000 or total<7000:', 'if total<=fork or gap<65000 or total<7100:')
source_code=source_code.replace('hit[pc]<10','hit[pc]<19').replace('priority=gap+total//6-bonus','priority=gap//3+total//9-bonus')
assert source_code.count('forced=')==1 and 'total<=fork' in source_code
def propose(n):
    f=D/'continue'/(n+'.json')
    if f.exists():return
    t=time.monotonic()
    assert fh(assets[n])==manifest[n]['sha256'] and fh(D/'images'/n)==canon[n]['capture']
    im=Image(n)
    need={(m,s) for m,s in todo if n==m}
    goals=sorted(s for m,s in need)
    assert all(im.ins[s][0]==0x8d for s in goals)
    dist=ns.distances(im,goals,640)
    gateways={p for p in im.entries if p in dist}
    paths=sorted(set(origins(n)),key=lambda x:(min(dist.get(x[1],4000),dist.get(x[0][-1]+1,4000)),len(x[0]),x))
    roots=[];branches={};holds=set()
    for seq,dest in paths:
        full=seq+(dest,)
        if dest in dist or seq[-1]+1 in dist or any(pc+1 in dist for pc in seq if pc in im.calls):
            roots.append((full,len(seq)))
        for j in range(len(seq)-2,-1,-1):
            pc=seq[j]
            if len(set(im.after[pc]))<2:continue
            alt=next(v for v in im.after[pc] if v!=seq[j+1])
            if alt not in dist or dist[alt]>215:continue
            sig=(pc,alt,seq[0])
            rank=(dist[alt],len(seq)-j,j)
            if sig not in branches or rank<branches[sig][0]:branches[sig]=(rank,full,j)
    ret=ns.retcost(im);leaves=cursor_leaf(im)
    cs=[];stats=[]
    for targets,cap,limit in [(roots,2200,41000),([(seq,j) for rank,seq,j in sorted(branches.values())],620,35000)]:
        if not targets:continue
        seeds=[(seq[0],[None]*10+[('f',0)],{},dict(prefix=seq,fork=j)) for seq,j in targets]
        r=engine(need,opaque=False,limit=limit,policy=source_code)(im,seeds,cap,dist,ret,leaves,gateways)
        stats.append(r['stats'])
        for c in r['candidates']:
            if c['path'] in holds:continue
            holds.add(c['path']);cs.append(c)
    save(f,dict(sample=n,sha256=fh(assets[n]),previous=baseline['ledger_sha256'],considered=goals,prefixes=len(paths),roots=len(roots),forks=len(branches),engine=sha(source_code.encode()),stats=stats,candidates=cs))
    print(n,len(goals),len(paths),len(roots),len(branches),sum(x.get('states',0) for x in stats),len(cs),len({c['site'] for c in cs}),round(time.monotonic()-t,1),flush=True)
if __name__=='__main__':
    (D/'continue').mkdir(exist_ok=True)
    with ProcessPoolExecutor(2) as pool:list(pool.map(propose,sys.argv[1:] or names))
