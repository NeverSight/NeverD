"""Rebuild the caller from instructions that assemble a table, without assuming a callback.
The scheduling predicate below is not a type assertion and contributes no facts."""
from extend import *
from verify_alloc import prove
prior=['fork','detour','second','older']
def tables(im):
    for i in sorted(im.starts):
        if im.ins[i][0]!=0x18:continue
        v=im.ins[i][4]&0xffffffff | im.ins[i+1][-1]<<32
        def method(t):
            loc=im.ro(t,8)
            return im.slot(loc) if loc is not None else None
        body=method(v+24)
        if body is None or im.ro(v+16,8) not in (1,2,4,8,16,32):continue
        yield i,body
def seeds(im):
    grouped=defaultdict(list)
    for pc,callee in tables(im):
        b=im.block(pc)
        if b in im.entries:
            grouped[b].append(pc);continue
        # Also retain the original entry if only an early guard separates it from construction.
        for pred in im.pred[b]:
            block=im.block(pred)
            if block in im.entries and pc-block<80 and im.ins[pred][0]!=0x95:grouped[block].append(pc)
        if callee+2 in im.starts and im.ins[callee][0]==0x18 and im.ins[callee+2][0]==0x95:
            grouped[b].append(pc)
    return sorted(grouped)
def walk(n,skip,name):
    dst=W/(name+'-search')/(n+'.json')
    if dst.exists():return
    im=Image(n);need={s for x,s in pending-skip if x==n}
    gates={s for s in im.starts if im.ins[s][0]==0x8d}
    dist=distances(im,need,1800)
    for v,cost in distances(im,gates,1400).items():dist.setdefault(v,cost+100)
    ways=seeds(im);cs=[];t=time.monotonic()
    if ways:
        regs=[None]*10+[('f',0)]
        raw=ns.format_walk(im,[(pc,regs,{},dict(source='table_constructor')) for pc in ways],14000,dist,retcost(im),cursor_leaf(im),set())
        cs=[c for c in raw.pop('candidates') if c['site'] in need]
    else:raw={}
    save(dst,dict(sample=n,previous=fh(ledger_path),engine=sha(deep.encode()),roots=ways,out=[dict(candidates=cs,**raw)]))
    print(n,len(ways),len(cs),len({c['site'] for c in cs}),round(time.monotonic()-t,1),flush=True)
def launch_stage(name,before,fn,names=programs):
    src,out=prep(name);skip=excluded(before)
    batch(partial(fn,skip=skip,name=name),names,3)
    batch(partial(verify,srcdir=src,outdir=out,skip=skip),names)
    print(name,len(excluded([name])-skip),flush=True)
if __name__=='__main__':launch_stage('construct',prior,walk,sys.argv[1:] or programs)
