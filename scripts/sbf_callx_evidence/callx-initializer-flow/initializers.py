"""Schedule the parent blocks that set up nested aggregate arguments before a
table literal. The table index and reachability estimate never bind the receiver."""
from continuations import *
from sample import near
from ancestry import material
from tagged import priority,tagged
eq=policy.replace('         choices.append((vertex,regs.copy(),mem.copy(),frames))','''         r2=regs.copy()
         if w==64 and k in ('Eq','Ne') and off and (vertex!=nxt)==(k=='Eq'):
            val=regs[s] if form=='BranchReg' else i&mask
            if regs[d] is None and isinstance(val,int):r2[d]=val
            elif form=='BranchReg' and regs[s] is None and isinstance(regs[d],int):r2[s]=regs[d]
         choices.append((vertex,r2,mem.copy(),frames))''')
assert 'r2=regs.copy()' in eq
eq=eq.replace('visits[pc]>=37','visits[pc]>=22').replace('hit[pc]<10','hit[pc]<9').replace('priority=gap+total//6-bonus','priority=gap//2+total//8-bonus').replace('bonus+=410','bonus+=670')
eq=eq.replace('if k in (\'Call\',\'CallX\') and v==nxt and guest!=None:bonus-=650','''if k in ('Call','CallX') and v==nxt and guest!=None:bonus-=155
        if k=='CallX' and v!=nxt:bonus+=210
        if v in gateways:bonus+=70
        if any(isinstance(t,tuple) for t in rr[:6]):bonus+=11''')
def levels(im,goals,dist,earlier):
    gates={x for x in dist if x in im.entries and dist[x]<290}
    calls={pc for pc in im.starts if im.ins[pc][0]==0x8d}
    close=ns.distances(im,calls,430)
    refs=defaultdict(set)
    for rec in material.get(im.n,[]):
        if rec['site'] not in goals:continue
        for pc in rec['literal']:refs[pc].add(rec['entry'])
        for addr,rels in rec['table']:
            for offset,ls in rels:
                if offset in (0,8,24,32,40,48,56):
                    for pc in ls:refs[pc].add(rec['entry'])
    images=ns.roots(im)
    best=defaultdict(list);units=Counter()
    for pc,addr in images.items():
        if pc not in close:continue
        dst=im.slot(addr)
        targets={dst} if dst in gates else set()
        if dst is None:
            for off in (0,8,24,32,40,48,56):
                value=im.ro(addr+off,8)
                if value is not None and im.slot(value) in gates:targets.add(im.slot(value))
        if not targets and pc not in refs:continue
        targets|=refs[pc]
        key=tuple(sorted(targets))
        b=im.block(pc);sig=key,tuple(im.ins[i][0] for i in range(pc,pc+11) if i in im.starts)
        units[sig]+=1
        score=close[pc]+(0 if pc in refs else 35)+39*(units[sig]-1)
        best[key].append((score,pc))
    ordered=sorted({(i,score,pc) for v in best.values() for i,(score,pc) in enumerate(sorted(v)[:6])})
    options={}
    def admit(root,rank):
        if root in im.starts:options[root]=min(options.get(root,1000000),rank)
    for idx,score,pc in ordered[:190]:
        base=idx*95+score
        segment=near(im,[pc],124,True)
        choices=[]
        for x,cost in segment.items():
            if cost<8:continue
            op,d,s,o,i=im.ins[x]
            shape=(op==0xbf and s==10) or (op==0x18 and im.ins[x+1][4] in (1,3))
            if not shape and x not in im.entries and x not in im.calls:continue
            b=im.block(x)
            rank=abs(cost-46)//3+(0 if shape else 18)+(0 if x in images else 6)
            choices.append((rank,b))
        for j,(r,b) in enumerate(sorted(set(choices))[:4]):admit(b,base+10*j+r)
        admit(im.block(pc),base+76)
    for seq,target in earlier:
        if not any(p in dist for p in [seq[-1]+1,target]):continue
        b=im.block(seq[0])
        for x,c in near(im,[b],135,True).items():
            if x in images or x in im.calls:admit(im.block(x),abs(62-c)+45)
    guards={}
    for pc,delta in dist.items():
        if delta>190:continue
        op,d,s,off,imm=im.ins[pc]
        if op not in (0x15,0x1d,0x55,0x5d) or not off:continue
        b=im.block(pc)
        for j in range(b,pc):
            if j in images:
                guards[b]=min(guards.get(b,10000),delta)
                break
    tag={s for s in goals if tagged((im.n,s))}
    tags=priority(im,tag) if tag else []
    for x,c in close.items():dist.setdefault(x,c+190)
    return sorted(options,key=lambda x:(options[x],x)),sorted(guards,key=lambda x:(guards[x],x)),tags,gates
def discover(n):
    f=D/'parents'/(n+'.json')
    if f.exists():return
    t=time.monotonic();im=Image(n)
    assert fh(assets[n])==manifest[n]['sha256']
    allgoals={s for x,s in todo if x==n}
    known={a['candidate']['site'] for a in rd(D/'screened'/f.name)['matches']}
    goals=allgoals-known
    dist=ns.distances(im,goals,1100)
    roots,guards,tags,gates=levels(im,goals,dist,origins(n))
    leaves=cursor_leaf(im);ret=ns.retcost(im);seen=set();cs=[];stats=[]
    phases=[(roots[:45],1760,63000,False),(guards[:96],480,31000,True),(roots[45:208],370,52000,False),(tags[:24][::-1],1400,28000,True)]
    for ix,(pts,cap,total,opaque) in enumerate(phases):
        if not pts:continue
        seeds=[(s,[None]*10+[('f',0)],{},dict(source='parent_block_'+str(ix))) for s in pts]
        res=engine({(n,s) for s in goals},opaque=opaque,limit=total,policy=eq)(im,seeds,cap,dist,ret,leaves,gates)
        stats.append(res['stats'])
        for c in res['candidates']:
            if c['path'] not in seen:
                cs.append(c);seen.add(c['path'])
    save(f,dict(sample=n,sha256=fh(assets[n]),previous=baseline['ledger_sha256'],considered=sorted(allgoals),already_proposed=sorted(known),roots=roots,guards=guards,tags=tags,engine=sha(eq.encode()),stats=stats,candidates=cs))
    print(n,len(goals),len(roots),len(guards),len(tags),sum(x['states'] for x in stats),len(cs),len({c['site'] for c in cs}),round(time.monotonic()-t,1),flush=True)
if __name__=='__main__':
    (D/'parents').mkdir(exist_ok=True)
    with ProcessPoolExecutor(2) as pool:list(pool.map(discover,sys.argv[1:] or names))
