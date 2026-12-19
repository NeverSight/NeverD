"""Share branch/entry decisions, never values, addresses or relationships between binaries."""
from constructor import *
from evidence import groups
import inspect
prior0=groups+['rejoin','resume']
def signature(im,pc):
    # Signature is for work scheduling only; all semantic decisions replay the receiving program.
    op=im.ins
    idx = pc
    r=[]
    for j in range(6):
        if idx not in im.starts:break
        r.append(op[idx][0]);idx+=1+(op[idx][0]==0x18)
    return tuple(r)
def token(im,pc,tgt):
    op=im.ins[pc][0]
    if op in (0x85,0x8d):return (2 if op==0x85 else 4)+(tgt!=pc+1)
    if op==0x95:return 6
    if len(im.after[pc])==2:return int(tgt!=pc+1)
def donors(n):
    ps=references(n)+[r['path'] for r in selected(prior0,n)]
    if not ps:return []
    im=Image(n)
    return [(signature(im,p[0]),[t for at,nxt in zip(p,p[1:]) if (t:=token(im,at,nxt))!=None]) for p in ps]
def emit():
    indexed=set()
    for n in programs:
        for sig,dec in donors(n):indexed.add((sig,tuple(dec)))
    save(W/'schedules.json',sorted(indexed))
    print('patterns',len(indexed),flush=True)
engine=deep.replace('length>220 and','False and').replace('2190','3200').replace('2210','3220')
engine=engine.replace('if guest not in leaves and guest!=nxt and (nextmem or any(isinstance(x,int) and x>>32==1 for x in nextregs)):', 'if guest!=nxt:')
engine=engine.replace('seed,first.copy(),initial.copy(),(),(),0','seed,first.copy(),initial.copy(),(),(),0,provenance["plan"]')
engine=engine.replace('mem,frames,prefix,length=heapq','mem,frames,prefix,length,trie=heapq')
engine=engine.replace('vk=(pc,','vk=(id(trie),pc,').replace("hit[pc]<12","hit[pc]<16")
engine=engine.replace('root=seed,**provenance','root=seed,source="instruction_schedule"')
engine=engine[:engine.index('        if not length and provenance')]+"""
        event=token(im,pc,v)
        child=trie if event is None else trie.get(event)
        if child is None:continue
        heapq.heappush(queue,(total,next(serial),v,rr,mm,fr,(*prefix,*run),total,child))
"""+engine[engine.index("    hit['root_budget_exhausted']"):]
engine=engine.replace('for seed,first,initial,provenance in sources:', 'for seed,first,initial,provenance in sources:\n    if hit["states"]>=330000:break')
def walk(n,skip,name):
    dst=W/(name+'-search')/(n+'.json')
    if dst.exists():return
    idx=W/'schedules.json'
    sched=defaultdict(dict)
    for sig,choices in rd(idx):
        node=sched[tuple(sig)]
        for choice in choices:node=node.setdefault(choice,{})
    shapes={s[0] for s in sched}
    im=Image(n);start=time.monotonic()
    regs=[None]*10+[('f',0)]
    roots=[]
    for pc in sorted(im.starts):
        if im.ins[pc][0] not in shapes:continue
        sig=signature(im,pc)
        if sig in sched:roots.append((pc,regs,{},dict(plan=sched[sig])))
    roots.sort(key=lambda r:(im.ins[r[0]][0]!=0x18,r[0] not in im.boundary))
    env=dict(vars(ns),pending=pending-skip,token=token)
    exec(compile(engine,'schedule','exec'),env)
    res=env['format_walk'](im,roots,7500,{},None,{},set())
    save(dst,dict(sample=n,previous=fh(ledger_path),schedule_sha256=fh(idx),engine=sha(engine.encode()),out=[res]))
    print(n,len(roots),res['stats']['states'],len(res['candidates']),len({c['site'] for c in res['candidates']}),round(time.monotonic()-start,2),flush=True)
def omit():
    return excluded(prior0)|{(r['sample'],r['slot']) for r in rd(W/'project-tested/replay.json')['rows'] if r['accepted']}
if __name__=='__main__':
    if not (W/'schedules.json').exists():emit()
    skip=omit()
    name='motif'
    src,dest=prep(name)
    batch(partial(walk,skip=skip,name=name),sys.argv[1:] or programs,1)
    batch(partial(verify,srcdir=src,outdir=dest,skip=skip),sys.argv[1:] or programs,1)
    print('new',len(excluded([name])-skip),flush=True)
