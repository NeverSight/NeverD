"""Look for repeated constructor/dispatcher paths using only the local instruction stream.
Previous paths order the search, not the proof. No initial registers or memory are supplied."""
from entry import *
from initializers import ns,engine,cursor_leaf,eq
from continuations import origins
from hints import extract
from concurrent.futures import ProcessPoolExecutor
from sample import near
import time
script=eq.replace("       elif k=='Neg':","""       elif k in ('UDiv','URem'):
        left=regs[d];right=regs[s] if form=='DstSrc' else i
        if type(right)==int and not right% (1<<w):break
        if type(left)==type(right)==int:
            a=left% (1<<w);b=right% (1<<w)
            regs[d]=a//b if k=='UDiv' else a%b
        else:regs[d]=None
       elif k=='Neg':""")
script=script.replace("        if guest!=nxt and (guest is None or (opaque and guest not in leaves)):", "        if guest!=nxt and (guest is None or opaque):")
script=script.replace("visits[pc]>=22","visits[pc]>=86").replace('hit[pc]<9','hit[pc]<14').replace('length>7400','length>11400').replace('<=7410','<=11410')
script=script.replace('        if gap<65000 or total<7000:',"""        if not fr and not mm and not any(isinstance(x,int) and x>>32==1 for x in rr) and total>650:continue
        # Rank by completed matched transitions, not just distance or slot count.
        # Only branch outcomes and concrete instruction data determine successors.
        if len(fr)<len(frames) and rr[0]==0:bonus+=280
        if k in ('Eq','Ne') and form=='BranchImm' and i==0 and d==0 and (v!=nxt)==(k=='Eq'):bonus+=190
        if k in ('Call','CallX') and v!=nxt:bonus+=90
        if k in ('Call','CallX') and v==nxt and guest is not None:bonus-=460
        if k=='CallX' and guest is None:bonus-=300
        if gap>65000:gap=2000
        priority=gap//5 + total//37 - bonus - 8*min(len(mm),48) - 10*len(fr)
        if total<11400:""")
assert "UDiv" in script and 'completed matched' in script
def before():
    target=E/'revisit'
    if target.is_dir() and len(list(target.glob("*.json")))==len(names):return
    target.mkdir(exist_ok=True)
    offers=defaultdict(list)
    for file,item in extract(D,'search',['continue','parents','orders','frontier']):
        n=item['sample']
        assert fh(assets[n])==item['sha256']
        offers[n].extend(c for c in item['candidates'] if (n,c['site']) in todo)
    for n in names:
        sites=sorted(s for a,s in todo if a==n)
        filtered={tuple(c['path']):c for c in offers[n]}
        save(target/(n+'.json'),dict(sample=n,previous=prior['ledger_sha256'],sha256=manifest[n]['sha256'],considered=sites,candidates=list(filtered.values())))
def roots(n):
    for s,t in origins(n):yield s,t
    for h in rd(D/'joint-proofs'/(n+'.json'))['hits']:
        c=h['candidate']
        assert sha(json.dumps(c['path']).encode()) in {v['path_hash'] for v in rd(D/'joint-positive'/(n+'.json'))['items']}
        yield tuple(c['path']),c['target']
def job(n):
    out=E/'numeric'/(n+'.json')
    if out.exists():return
    t=time.monotonic();im=Image(n);assert fh(assets[n])==manifest[n]['sha256']
    need={(a,s) for a,s in todo if a==n}
    goals=sorted(s for a,s in need)
    assert all(im.ins[x][0]==0x8d for x in goals)
    dist=ns.distances(im,goals,1130)
    entry={x for x in im.entries if dist.get(x,9999)<240}
    leaves=cursor_leaf(im);ret=ns.retcost(im)
    paths=list(roots(n));old=rd(E/'revisit'/out.name)['candidates']
    grouped=defaultdict(list)
    for path,dest in paths+[(c['path'],c['target']) for c in old]:
        prior_edges=sum(im.ins[x][0]==0x8d for x in path)
        has_div=any(im.ins[x][0] in (0x37,0x3f,0x97,0x9f,0x34,0x3c,0x94,0x9c) for x in path)
        grouped[path[0]].append((int(path[-1] in goals)*18+min(prior_edges,15)*2+11*has_div+8*(dest in entry),len(path)))
    given=sorted(grouped,key=lambda x:(-max(grouped[x])[0],-max(grouped[x])[1],x))
    selected={}
    for root in given:
        for pc,cost in near(im,[root],83,True).items():
            if cost<3 or pc in grouped:continue
            op,d,s,off,i=im.ins[pc]
            if op==0x18 and im.ins[pc+1][4]==1 or op==0xbf and s==10 or op==0x7b and d==10:
                idx=im.block(pc)
                if idx not in grouped:
                    value=(abs(24-cost)+20*(op!=0x18)-max(grouped[root])[0],pc)
                    selected[idx]=min(selected.get(idx,value),value)
    previous=sorted(selected,key=lambda x:selected[x])
    occupied={tuple(c['path']) for c in old}
    phases=[(given[:7],5300,28800,False),(given[7:29],1200,21600,False),(previous[:21],1250,22400,True)]
    cs=[];stats=[]
    for j,(points,cap,budget,opaque) in enumerate(phases):
        if not points:continue
        src=[(s,[None]*10+[('f',0)],{},dict(source='numeric_'+str(j))) for s in points]
        res=engine(need,opaque=opaque,limit=budget,policy=script)(im,src,cap,dist,ret,leaves,entry)
        stats.append(res['stats'])
        for c in res['candidates']:
            if c['path'] in occupied:continue
            cs.append(c);occupied.add(c['path'])
    save(out,dict(sample=n,previous=prior['ledger_sha256'],sha256=manifest[n]['sha256'],considered=goals,engine=sha(script.encode()),roots=given,earlier=previous[:21],stats=stats,candidates=cs))
    print(n,len(goals),len(given),sum(x.get('states',0) for x in stats),len(cs),len({c['site'] for c in cs}),round(time.monotonic()-t,2),flush=True)
if __name__=='__main__':
    before()
    (E/'numeric').mkdir(exist_ok=True)
    sortkey=lambda n:(n not in ('saber','bonkswap','meteora-dlmm','aquifer'),-len(rd(E/'revisit'/(n+'.json'))['candidates']),n)
    with ProcessPoolExecutor(2) as pool:list(pool.map(job,sys.argv[1:] or sorted(names,key=sortkey)))
