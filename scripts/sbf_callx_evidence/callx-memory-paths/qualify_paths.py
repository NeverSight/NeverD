"""Re-run native evidence, references, negative controls and trace inventory on release binaries."""
from checking import *
from running import release
import review as prior_review
import time,copy
groups={'revisit':'revisit-ok','numeric':'numeric-ok'}
def bindings(dest,wid,expanded=True):
    if expanded:enable()
    cert.wid=wid;cert.z=po.z=D;cert.Image=Image;cert.checks=dest
def candidate(args):
    n,dest,wid,groups=args
    f=dest/(n+'.json')
    hashes={g:fh(D/folder/f.name) for g,folder in groups.items()}
    if f.exists():
        row=rd(f);assert row['worker']==wid and row['inputs']==hashes;return
    bindings(dest,wid)
    work=[]
    for g,folder in groups.items():
        rec=rd(D/folder/f.name)
        assert rec['checker']==sha(extended.encode()) and rec['previous']==fh(source) and rec['sources'][g]==fh(D/g/f.name)
        assert rec['sample']==n and rec['sha256']==manifest[n]['sha256']==fh(assets[n])
        work+=rec['matches']
    if work:im=Image(n);leaves=va.cursor_leaf(im)
    taken=set();seen=set();stats=Counter();hits=[];bad=[]
    for item in sorted(work,key=lambda item:len(item['candidate']['path'])):
        c=item['candidate'];s=c['site'];path=tuple(c['path'])
        if s in taken or path in seen:continue
        seen.add(path)
        assert (n,s) in todo and not {'trace','registers','prior_cells','origin','assumed_callback','callback_step'}&c.keys()
        outcome,res=va.test_candidate(im,c,leaves,dest)
        stats[outcome]+=1
        if outcome=='passed':
            taken.add(s);hits.append(dict(res,group=item['group'],extra_scalar=item['uses_equality']))
        else:bad.append(dict(site=s,reason=outcome,record=res))
    save(f,dict(sample=n,previous=fh(source),worker=wid,inputs=hashes,checker=sha(extended.encode()),hits=hits,failed=bad,stats=stats))
    if stats:print(n,dict(stats),flush=True)
def repeat_one(args):
    n,src,dest,wid=args
    bindings(dest,wid)
    path=src/(n+'.json')
    doc=rd(path)
    assert doc['previous']==fh(source) and doc['worker']==wid and doc['checker']==sha(extended.encode())
    rows=[]
    for h in doc['hits']:
        c=h['candidate'];assert (n,c['site']) in todo
        assert all(not arg.startswith(('--assume-','--origin-','--trace-')) for v in (h['full'],h['control']) for arg in v['command'])
        rows.append((h['group'],path,path,dict(c,mode='static'),[h['full'],h['control']]))
    cert.sample((n,rows))
    return n,fh(dest/path.name)
def new(label,wid,groups):
    t=D/(label+'-proofs');t.mkdir(exist_ok=True)
    with ProcessPoolExecutor(2) as pool:list(pool.map(candidate,[(n,t,wid,groups) for n in names]))
    matched=sorted(n for n in names if rd(t/(n+'.json'))['hits'])
    assert matched
    for run in ('positive','repeat'):
        dest=D/(label+'-'+run);dest.mkdir(exist_ok=True)
        with ProcessPoolExecutor(2) as pool:
            hashes=dict(pool.map(repeat_one,[(n,t,dest,wid) for n in matched]))
        records=[(n,r) for n in matched for r in rd(dest/(n+'.json'))['items']]
        keys={(n,r['slot']) for n,r in records}
        assert len(keys)==len(records) and keys<=todo
        out=dict(worker=wid,baseline=fh(source),sites=len(records),programs=len(matched),steps=sum(r['steps'] for _,r in records),
                 controls=Counter(s['status'] for _,r in records for s in r['results'][1:]),
                 normal_returns=sum(bool(r['normal_returns']) for _,r in records),stages=Counter(r['stage'] for _,r in records),
                 frontier=len(keys&both),remaining=len(todo-keys),extra_scalar=sum(h['extra_scalar'] for n in matched for h in rd(t/(n+'.json'))['hits']))
        print(run,out,flush=True);save(dest/'index.json',dict(out,hashes=hashes))
    assert rd(D/(label+'-positive/index.json'))==rd(D/(label+'-repeat/index.json'))
history=[(old,'joint-positive','3033'),(V,'candidate-positive','3020'),(W,'synced-rechecks','3016'),(Z,'final-rechecks','3012')]
def previous_job(args):
    n,dest,wid=args
    target=dest/(n+'.json')
    if target.exists():assert rd(target)['worker']==wid;return
    bindings(dest,wid,False)
    assert fh(assets[n])==manifest[n]['sha256']
    prior_review.V=D;prior_review.todo=todo
    im=Image(n);items=[]
    for folder,sub,tag in history:
        if not (folder/sub/target.name).exists():continue
        for row,c,requests in prior_review.inspect_previous(folder,sub,n):
            data=None
            if c['mode']=='projection':
                data=(D/c['trace']).read_bytes()
                assert sha(data)==c['trace_sha256'] and c['path'][1]!=c['recorded_successor']
            else:assert not c.get('trace')
            proof=original(im,c,data)
            assert proof and im.slot(proof['expression_result'])==c['target']
            got=[cert.repeat(n,c,r) for r in requests]
            assert row['results']==got and got[0]['target']==c['target']
            assert len(got)>1 and all(x['target']!=c['target'] for x in got[1:])
            items.append(dict(version=tag,slot=c['site'],target=c['target'],mode=c['mode'],results=got,source_sha256=fh(folder/sub/target.name)))
    save(target,dict(worker=wid,items=items))
    print(n,len(items),flush=True)
def past(label,wid):
    dest=D/(label+'-previous');dest.mkdir(exist_ok=True)
    ns=sorted({p.stem for folder,sub,tag in history for p in (folder/sub).glob('*.json') if p.stem!='index'})
    with ProcessPoolExecutor(2) as pool:list(pool.map(previous_job,[(n,dest,wid) for n in ns]))
    result={}
    for ver,expected in [('3033',(48,48,48)),('3020',(277,277,277)),('3016',(137,137,187)),('3012',(851,837,1065))]:
        rows=[(n,r) for n in ns for r in rd(dest/(n+'.json'))['items'] if r['version']==ver]
        total=len(rows);sites=len({(n,r['slot']) for n,r in rows});controls=sum(len(r['results'])-1 for n,r in rows)
        assert (total,sites,controls)==expected
        result[ver]=dict(paths=total,sites=sites,controls=controls)
    print(result);save(dest/'index.json',dict(worker=wid,versions=result,hashes={n:fh(dest/(n+'.json')) for n in ns}))
def traces(label,wid):
    common.z=D
    assert fh(D/'sources.json')==fh(old/'sources.json')==fh(V/'sources.json')==fh(Z/'sources.json')
    dest=D/(label+'-observed');dest.mkdir(exist_ok=False)
    exec(compile((Z/'trace_replay.py').read_text().replace("folder=z/'measurements'/ident[:16]",'folder=outpath'),'offline-traces','exec'),dict(outpath=dest))
    verified=rd(dest/'actual.json')
    assert verified['worker_sha256']==wid and verified==dict(rd(old/'candidate-observed/actual.json'),worker_sha256=wid)
    exec(compile((Z/'quantum-replay.py').read_text().replace("out=z/'quantum-replay'","out=outpath/'quantum-replay'"),'independent-entry','exec'),dict(outpath=dest))
if __name__=='__main__':
    cmd=sys.argv[1]
    if cmd=='inputs':
        enable()
        prior_review.V=D;prior_review.todo=todo
        for folder,sub,tag in history:
            items=[]
            for f in sorted((folder/sub).glob('*.json')):
                if f.stem!='index':items.extend(prior_review.inspect_previous(folder,sub,f.stem))
            print(tag,len(items),sum(len(t[-1])-1 for t in items),flush=True)
        sys.exit()
    label=sys.argv[2]
    identity0=release(label);wid=identity0['worker_sha256']
    if cmd=='new':
        g=rd(D/'phases.json')
        visits={(n,r['candidate']['site']) for group in g.values() for n in names for r in rd(D/group/(n+'.json'))['matches']}
        print('independent',len(visits),flush=True)
        new(label,wid,g)
        save(D/'scope.json',dict(groups=g,scalar_union=len(visits),scope=label,worker=wid))
    elif cmd=='past':past(label,wid)
    elif cmd=='traces':traces(label,wid)
    else:raise ValueError(cmd)
    assert identity0==release(label)
