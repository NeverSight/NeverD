from chains import *
from tagged import prev
import inspect
material=rd(V/'census.json')['programs']
def roots_for(im,points):
    # Recover the incoming argument to a wrapper, not merely the local function pointer.
    # The predecessor scan schedules one or two real callers. No state crosses this boundary.
    ranked={};up=defaultdict(set);back={}
    def offer(b,dist):
        if b in im.starts:ranked[b]=min(ranked.get(b,1000000),dist)
    for t in points:
        b=im.block(t)
        offer(b,0);offer(t,14)
        reach=near(im,{t},55)
        for pc,cost in reach.items():
            if pc in im.entries:up[pc].add(t)
            if pc!=b and im.ins[pc][0]==0x18 and im.ins[pc+1][4]==1:
                offer(im.block(pc),12+cost)
    for fun in sorted(up):
        callers=im.direct.get(fun,())
        for pc in sorted(callers)[:36]:
            block=im.block(pc)
            pointer=[p for p in range(max(block,pc-22),pc) if p in im.starts and im.ins[p][0]==0x18 and im.ins[p+1][4]==1]
            offer(block,5 if pointer else 22)
            if pointer:offer(min(pointer),10)
            if block in im.entries and len(callers)<5:
                for pr in im.direct.get(block,())[:10]:offer(im.block(pr),28)
    return sorted(ranked,key=lambda p:(ranked[p],p))
def requests(im):
    plan=defaultdict(set);roots=set();observed=set();refs={}
    for row in material[im.n]:
        entry=row['entry'];plan[entry].add(row['site'])
        ways=set(row['literal'])
        for site in ways:
            assert site in im.starts and im.ins[site][0]==0x18
            assert im.slot((im.ins[site][4]&0xffffffff)|(im.ins[site+1][4]<<32))==entry
        for addr,candidates in row['table']:
            for off,sites in candidates:
                if off!=24:continue
                assert im.slot(im.ro(addr,8))==entry
                for pc in sites:
                    assert pc in im.starts and im.ins[pc][0]==0x18 and (im.ins[pc][4]&0xffffffff)|(im.ins[pc+1][4]<<32)==addr-off
                    ways.add(pc)
        assert ways
        roots.update(ways);refs[row['site']]=sorted(ways)
    return roots,plan,refs
policy=script.replace('length>3700','length>7400').replace('<=3710','<=7410').replace('len(frames)<19','len(frames)<38')
policy=policy.replace('sum(f[1]==guest for f in frames)<2','sum(f[1]==guest for f in frames)<4')
policy=policy.replace('gap<65000 or (total<670 and len(fr)<10)','gap<65000 or total<7000').replace("hit[pc]<20","hit[pc]<10")
policy=policy.replace("if k in ('Call','CallX'):", "if k in ('Call','CallX'):",1)
policy=policy.replace("        if k=='CallX' and pc in gateways and guest is not None:", """        if k=='CallX':
          hit['calls_attempted']+=1
          if guest is not None:hit['known_operands']+=1
          if guest in gateways:hit['complete_entry']+=1
        if k=='CallX' and guest in gateways:""")
policy=policy.replace("        if k=='Eq' and form=='BranchImm'", """        if k=='CallX' and v in gateways:bonus+=410
        if k=='Eq' and form=='BranchImm'""")
def visit(n,debug=False):
    f=V/'ancestry'/(n+'.json')
    if f.exists() and not debug:return
    start0=time.monotonic();assert fh(assets[n])==manifest[n]['sha256']
    im=Image(n)
    points,plan,refs=requests(im);starts=roots_for(im,points)
    done=prev('chain') | {(n,c['candidate']['site']) for c in rd(V/'tagged'/f.name)['hits']} if (V/'tagged'/f.name).is_file() else prev('chain')
    need={(x,s) for x,s in todo-done if x==n and before[x,s]['origin_audit'].get('field_offset')!=0}
    goals={s for x,s in need}
    callbacks={i for i in im.starts if im.ins[i][0]==0x8d}
    dist=ns.distances(im,goals,830);ret=ns.retcost(im);leaves=cursor_leaf(im)
    for pc,c in ns.distances(im,callbacks,370).items():dist.setdefault(pc,c+185)
    cs=[];stats=[];bridges=[]
    if debug:starts=debug
    for ix,(pts,cap,total) in enumerate(((starts[:20],2100,35800),(starts[20:64],800,24000),(starts[64:122],370,12500))):
        if not pts:continue
        seeds=[(s,[None]*10+[('f',0)],{},dict(source='reference_ancestry'+str(ix))) for s in pts]
        res=engine(need,record=bool(debug),limit=total,policy=policy)(im,seeds,cap,dist,ret,leaves,set(plan))
        cs+=res['candidates'];stats.append(res['stats'])
        bridges+=[dict(site=pc,entry=target,root=path[0],steps=len(path),path=path) for pc,target,path in res['bridges']]
    record=verify(im,cs,V if debug else f.parent)
    if not debug:save(f,dict(record,engine=sha(policy.encode()),roots=starts,origins=refs,stats=stats,candidates=cs,entries=bridges))
    print(n,len(points),len(starts),len(bridges),len({x['entry'] for x in bridges}),len(cs),len({c['site'] for c in cs}),dict(record['counts']),round(time.monotonic()-start0,2),flush=True)
if __name__=='__main__':
 if sys.argv[1]=='debug':visit(sys.argv[2],list(map(int,sys.argv[3:])))
 else:
    todo_programs=sys.argv[2:] or sorted(material,key=lambda n:(-len(material[n]),n))
    launch('ancestry',visit,todo_programs,2)
    print('added',len(prev('ancestry')))
