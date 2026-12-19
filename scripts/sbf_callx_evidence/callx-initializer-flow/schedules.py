"""Reuse a control-flow choice order, never a concrete value or edge.
All candidate operands and successor PCs come from the local image."""
from initializers import *
import motifs
from functools import partial
def collect(n):
    batches=[rd(D/'screened'/(n+'.json'))]
    if (D/'parent-screen'/(n+'.json')).exists():batches.append(rd(D/'parent-screen'/(n+'.json')))
    paths=[r['candidate']['path'] for doc in batches for r in doc['matches']]
    if not paths:return []
    im=Image(n);choices=set()
    for seq in paths:
        prefix=[]
        for i in reversed(range(len(seq)-1)):
            pc=seq[i]
            action=motifs.token(im,pc,seq[i+1])
            if action is not None:prefix.append(action)
            if i and (i>180 or im.ins[pc][0]!=0x18):continue
            if prefix:
                sig=motifs.signature(im,pc)
                choices.add((sig[:3 if sig[0]==0x18 else 4],tuple(reversed(prefix))))
    return sorted(choices)
pattern=D/'decision-orders.json'
sched=eq.replace('if guest!=nxt and (guest is None or (opaque and guest not in leaves)):', 'if guest!=nxt:')
sched=sched.replace('seed,first.copy(),initial.copy(),(),(),0','seed,first.copy(),initial.copy(),(),(),0,provenance["plan"]')
sched=sched.replace('mem,frames,prefix,length=heapq','mem,frames,prefix,length,trie=heapq')
sched=sched.replace('vk=(pc,','vk=(id(trie),pc,').replace('root=seed,**provenance','root=seed,source="control_choices"')
sched=sched[:sched.index('        if not length and provenance')]+"""
        event=token(im,pc,v)
        child=trie if event is None else trie.get(event)
        if child is None:continue
        heapq.heappush(queue,(total,next(serial),v,rr,mm,fr,(*prefix,*run),total,child))
"""+sched[sched.index("    hit['root_budget_exhausted']"):]
def job(n):
    f=D/'orders'/(n+'.json')
    if f.exists():return
    start=time.monotonic();im=Image(n)
    assert fh(assets[n])==manifest[n]['sha256']
    considered=sorted(s for x,s in todo if x==n)
    known={r['candidate']['site'] for r in rd(D/'screened'/f.name)['matches']}
    need={(n,s) for s in considered if s not in known}
    trie=defaultdict(dict)
    for sig,steps in rd(pattern):
        node=trie[tuple(sig)]
        for step in steps:node=node.setdefault(step,{})
    ops={k[0] for k in trie};hits=[]
    for pc in sorted(im.starts):
        op=im.ins[pc][0]
        if op not in ops:continue
        sig=motifs.signature(im,pc)[:3 if op==0x18 else 4]
        if sig in trie:hits.append(pc)
    seeds=[(pc,[None]*10+[('f',0)],{},dict(plan=trie[motifs.signature(im,pc)[:3 if im.ins[pc][0]==0x18 else 4]])) for pc in hits]
    env=dict(vars(ns),pending=need,token=motifs.token,record=False,opaque=False,limit=280000)
    exec(compile(sched,'control-choices','exec'),env)
    res=env['format_walk'](im,seeds,4200,{},None,{},set())
    same={tuple(c['path']) for c in rd(D/'continue'/f.name)['candidates']}
    cs=[c for c in res['candidates'] if c['path'] not in same]
    save(f,dict(sample=n,sha256=fh(assets[n]),previous=baseline['ledger_sha256'],considered=considered,roots=len(hits),schedule=fh(pattern),engine=sha(sched.encode()),stats=res['stats'],candidates=cs))
    print(n,len(hits),res['stats']['states'],len(cs),len({c['site'] for c in cs}),round(time.monotonic()-start,1),flush=True)
if __name__=='__main__':
    (D/'orders').mkdir(exist_ok=True)
    with ProcessPoolExecutor(2) as pool:
        if not pattern.exists():
            sigs={v for group in pool.map(collect,names) for v in group}
            save(pattern,sorted(sigs));print('schedules',len(sigs),flush=True)
        list(pool.map(job,sys.argv[1:] or names))
