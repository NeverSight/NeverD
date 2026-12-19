"""EXPERIMENT ONLY (never certified): keep stack facts across stores through unknown
addresses to estimate what heap/stack disjointness would unlock. Second guided round: the same engine and argument-setup schedule, larger state
budgets and more roots, aimed only at sites no certified route covers yet."""
import os
from seek import *
import seek as _seek
script=_seek.script.replace('if adr is None:mem.clear();return','if adr is None:\n  for kk in list(mem):\n   if not (isinstance(kk[0],tuple) or (isinstance(kk[0],int) and 2<<32<=kk[0]<3<<32)):del mem[kk]\n  return')
assert script!=_seek.script
_keep='\n           for kk in list(nextmem):\n            if not (isinstance(kk[0],tuple) or (isinstance(kk[0],int) and 2<<32<=kk[0]<3<<32)):del nextmem[kk]'
assert script.count('          else:nextmem.clear()\n')==1
script=script.replace('          else:nextmem.clear()\n','          elif dest is None:'+_keep+'\n          else:nextmem.clear()\n')
plan=E/'arrangements.json'
def derive():
 count=Counter()
 for n in names:
    f=n+'.json';raw=(E/'images'/n).read_bytes()
    assert sha(raw)==canon[n]['capture']
    patterns=set()
    for folder in ['numeric-ok','revisit-ok']:
        for item in rd(E/folder/f)['matches']:
            code=[]
            for pc in item['candidate']['path'][:160]:
                op=raw[32+8*pc]
                if op==0x85:
                    if 0x18 in code:
                        for ll in [5,8,12,18]:
                            if len(code)>=ll:patterns.add(tuple(code[-ll:]))
                    code=[]
                elif op==0x8d or op==0x95:code=[]
                else:code.append(op)
    count.update(patterns)
 save(plan,[dict(tail=list(sig),weight=value) for sig,value in sorted(count.items())])
 print('argument configurations',len(count),flush=True)
def choose(im,done,target,known):
    weights={tuple(r['tail']):r['weight'] for r in rd(plan)}
    calls={k for k in im.starts if im.ins[k][0]==0x8d}
    nearcall=ns.distances(im,calls,460)
    group=defaultdict(list)
    for pc,to in im.calls.items():
        if to not in nearcall and pc+1 not in nearcall:continue
        begin=im.block(pc)
        if pc-begin<5:continue
        seq=[x for x in range(max(begin,pc-32),pc) if x in im.starts]
        codes=tuple(im.ins[x][0] for x in seq)
        if 0x18 not in codes:continue
        bb=[(k,weights[codes[-k:]]) for k in (5,8,12,18) if k<=len(codes) and codes[-k:] in weights]
        argptr=any(im.ins[x][0]==0xbf and im.ins[x][2]==10 for x in seq)
        if not bb and not (argptr and codes.count(0x18)>=2):continue
        p=max([size+12*min(value,4) for size,value in bb] or [0])
        sig=(to,codes[-8:])
        score=10*p+40*argptr-min(nearcall.get(to,200),150)-min(target.get(to,120),110)
        for j,root in enumerate(dict.fromkeys([begin,seq[-min(12,len(seq))]])):
            if root in done:continue
            rank=score-75*j
            if any(im.ins[m][0]==0x18 and im.ins[m+1][4]==1 for m in seq if m>=root):
                group[sig].append((rank,root))
    picks={}
    for key,values in group.items():
        values=sorted(set(values),key=lambda t:(-t[0],t[1]))
        for idx,(rank,root) in enumerate(values[:14]):
            picks[root]=max(rank-36*idx,picks.get(root,-10000))
    # Replay known productive basic blocks starting one predecessor earlier as
    # well. No register from the shorter path is copied to the new start.
    for block in known:
        for p,d in near(im,[block],115,True).items():
            if d<8:continue
            if im.ins[p][0] not in (0x18,0x85,0x7b):continue
            b=im.block(p)
            if b not in done:picks[b]=max(picks.get(b,-10000),260-abs(42-d))
    return sorted(picks,key=lambda k:(-picks[k],k))
def guide(n):
 out=E/'experiment-opt2'/(n+'.json')
 if out.exists():return
 start=time.monotonic();im=Image(n)
 assert fh(assets[n])==manifest[n]['sha256']
 earlier=rd(E/'numeric'/out.name)
 goal=earlier['considered']
 prior_hits=[v['candidate'] for g in ('numeric-ok','revisit-ok') for v in rd(E/g/out.name)['matches']]
 prior_sites={r['site'] for r in prior_hits}
 covered=set()
 for label in os.environ['CERTIFIED'].split(','):
    f=E/(label+'-positive')/(n+'.json')
    if f.exists():covered|={it['slot'] for it in rd(f)['items']}
 need={(n,s) for s in goal if s not in covered}
 assert set(goal)=={s for a,s in todo if a==n}
 dist=ns.distances(im,goal,1100)
 done=set(earlier['roots'][:29])|set(earlier['earlier'])
 pick=choose(im,done,dist,{c['root'] for c in prior_hits})
 stats=[];cs=[];used=set()
 if pick and need:
    gates={x for x in im.entries if dist.get(x,9999)<240}
    ret=ns.retcost(im);leaves=cursor_leaf(im)
    for j,(xs,cap,budget) in enumerate([(pick[:23],6200,114000),(pick[23:74],2080,75200),(pick[74:260],900,26000)]):
        if not xs:continue
        src=[(x,[None]*10+[('f',0)],{},dict(source='argument_shapes2_'+str(j))) for x in xs]
        result=engine(need,opaque=True,limit=budget,policy=script)(im,src,cap,dist,ret,leaves,gates)
        stats.append(result['stats'])
        for c in result['candidates']:
            if c['path'] in used:continue
            used.add(c['path']);cs.append(c)
 obj=dict(certified_excluded=sorted(covered),sample=n,previous=prior['ledger_sha256'],sha256=manifest[n]['sha256'],considered=goal,earlier=sorted(prior_sites),engine=sha(script.encode()),schedule=fh(plan),scheduled=pick[:260],stats=stats,candidates=cs)
 temp=out.with_suffix('.tmp');save(temp,obj);temp.replace(out)
 print(n,len(pick),sum(r.get('states',0) for r in stats),len(cs),len({c['site'] for c in cs}),round(time.monotonic()-start,2),flush=True)
if __name__=='__main__':
 (E/'experiment-opt2').mkdir(exist_ok=True)
 if not plan.exists():derive()
 with ProcessPoolExecutor(2) as pool:list(pool.map(guide,sys.argv[1:] or names))
