"""Reconstruct qualified path and deletion checks; do not run archived commands."""
from batch import *
from progress import selected,stages
from chains import verify,cert,po,prove,checked,ProcessPoolExecutor
from verifier import observe
import itertools
import copy
freshstages=['chain','tagged','ancestry','other']
def inspect_previous(folder,sub,n):
    src=folder/sub/(n+'.json')
    obj=rd(src)
    assert obj['sample']==n and obj['manifest']==manifest[n]['sha256']
    assert obj['worker']==rd(folder/'final-verification.json')['worker_sha256']
    details=[]
    for row in obj['items']:
        p=folder/row['source'];f=folder/row['verification']
        assert fh(p)==row['source_hash'] and fh(f)==row['verification_hash']
        s=row['slot'];t=row['target']
        assert (n,s) not in todo
        item=next(i for i in rd(p)['hits'] if i.get('candidate',i)['site']==s and i.get('candidate',i)['target']==t)
        c=dict(item.get('candidate',item),mode=row['mode'])
        assert sha(json.dumps(c['path']).encode())==row['path_hash'] and c['path'][-1]==s
        if f==p:requests=[item['full'],item['control']]
        else:
            records=rd(f)
            requests=next(w['results'] for w in records.get('rows',records.get('checks')) if w['accepted'] and w['sample']==n and w['slot']==s and w['numeric']==t)
        for req in requests:
            cmd=req['command'];assert Path(cmd[0]) in (worker,W/'previous-worker')
            cmd[0]=str(worker)
            for i,arg in enumerate(cmd):
                if arg.startswith(str(folder)+'/bank-programs/') or arg.startswith('--trace-registers='+str(folder)+'/traces/'):
                    cmd[i]=arg.replace(str(folder)+'/',str(V)+'/')
        details.append((row,c,requests))
    return details
def previous_job(args):
    n,dest,wid=args
    target=dest/(n+'.json')
    if target.exists():
        assert rd(target)['worker']==wid
        return
    assert fh(assets[n])==manifest[n]['sha256']
    cert.wid=wid;cert.z=po.z=V;cert.checks=dest;cert.Image=Image
    im=Image(n);items=[]
    for folder,sub,tag in [(W,'synced-rechecks','3016'),(Z,'final-rechecks','3012')]:
        if not (folder/sub/target.name).exists():continue
        for row,c,requests in inspect_previous(folder,sub,n):
            data=None
            if c['mode']=='projection':
                data=(V/c['trace']).read_bytes()
                assert sha(data)==c['trace_sha256'] and c['path'][1]!=c['recorded_successor']
            else:assert not c.get('trace')
            proof=prove(im,c,data)
            assert proof and im.slot(proof['expression_result'])==c['target']
            got=[cert.repeat(n,c,r) for r in requests]
            assert row['results']==got and got[0]['target']==c['target']
            assert len(got)>1 and all(x['target']!=c['target'] for x in got[1:])
            items.append(dict(version=tag,slot=c['site'],target=c['target'],mode=c['mode'],results=got,source_sha256=fh(folder/sub/target.name)))
    save(target,dict(worker=wid,items=items))
    print(n,len(items),flush=True)
def past(label,wid):
    dest=V/(label+'-previous');dest.mkdir(exist_ok=True)
    ns=sorted({p.stem for folder,sub in [(W,'synced-rechecks'),(Z,'final-rechecks')] for p in (folder/sub).glob('*.json') if p.stem!='index'})
    with ProcessPoolExecutor(2) as pool:list(pool.map(previous_job,[(n,dest,wid) for n in ns]))
    result={}
    for ver in ('3016','3012'):
        rows=[(n,r) for n in ns for r in rd(dest/(n+'.json'))['items'] if r['version']==ver]
        total=len(rows);sites=len({(n,r['slot']) for n,r in rows});controls=sum(len(r['results'])-1 for n,r in rows)
        assert (total,sites,controls)==((137,137,187) if ver=='3016' else (851,837,1065))
        result[ver]=dict(paths=total,sites=sites,controls=controls)
    print(result);save(dest/'index.json',dict(worker=wid,versions=result,hashes={n:fh(dest/(n+'.json')) for n in ns}))
def check_proposals(args):
    n,src,dest,wid=args;target=dest/(n+'.json')
    if target.exists():
        old=rd(target);assert old['worker']==wid and old['input_sha']==fh(src)
        return
    assert fh(assets[n])==manifest[n]['sha256']
    data=rd(src);assert data['sample']==n and data['sha256']==fh(assets[n]) and data['previous']==fh(source)
    assert all(str(c['site']) in data['considered'] and not set(c)&{'assumed_callback','trace','registers','origin','prior_cells','callback_step'} for c in data['candidates'])
    if data['candidates']:
        result=verify(Image(n),data['candidates'],dest)
        assert result['previous']==fh(source) and result['checker']==sha(checked.encode())
        result.update(worker=wid,input_sha=fh(src))
    else:result=dict(sample=n,worker=wid,hits=[],counts={},input_sha=fh(src),previous=fh(source),checker=sha(checked.encode()))
    save(target,result)
    if result['counts']:print(n,result['counts'],flush=True)
def validate(label,wid,group):
    src=V/group;dest=V/(label+'-'+group);dest.mkdir(exist_ok=True)
    sources=sorted(src.glob('*.json'))
    with ProcessPoolExecutor(2) as pool:list(pool.map(check_proposals,[(f.stem,f,dest,wid) for f in sources]))
    print('validated',len(sources),sum(len(rd(dest/f.name)['hits']) for f in sources))
def replay_job(args):
    n,rows,dest,wid=args
    cert.wid=wid;cert.z=po.z=V;cert.checks=dest;cert.Image=Image
    assert fh(assets[n])==manifest[n]['sha256']
    cert.sample((n,rows))
    return n,fh(dest/(n+'.json'))
def replay(label,wid,groups,run):
    dest=V/(label+'-'+run);dest.mkdir(exist_ok=True)
    by=defaultdict(list);seen=set()
    for stage in groups:
        for file in sorted((V/stage).glob('*.json')):
            doc=rd(file);n=file.stem
            assert doc['worker']==(worker_sha if stage in freshstages else wid)
            assert doc['previous']==fh(source) and doc['checker']==sha(checked.encode()) and doc['sample']==n
            for row in doc['hits']:
                c=row['candidate'];key=(n,c['site'])
                if key in seen:continue
                assert key in todo and c['path'][0]==c['root'] and c['path'][-1]==key[1]
                assert not {'assumed_callback','trace','registers','origin','prior_cells','callback_step'}&c.keys()
                assert all(not arg.startswith(('--assume-','--origin-','--trace-')) for req in (row['full'],row['control']) for arg in req['command'])
                seen.add(key);by[n].append((stage,file,file,dict(c,mode='static'),[row['full'],row['control']]))
    with ProcessPoolExecutor(2) as pool:
        hashes=dict(pool.map(replay_job,[(n,rows,dest,wid) for n,rows in sorted(by.items(),key=lambda x:-len(x[1]))]))
    rows=[(n,c) for n in sorted(by) for c in rd(dest/(n+'.json'))['items']]
    assert len(rows)==len(seen) and seen=={(n,c['slot']) for n,c in rows}
    out=dict(worker=wid,baseline=fh(source),sites=len(rows),programs=len(hashes),steps=sum(r['steps'] for n,r in rows),controls=Counter(x['status'] for n,r in rows for x in r['results'][1:]),normal_returns=sum(bool(r['normal_returns']) for n,r in rows),stages=Counter(r['stage'] for n,r in rows),frontier=len(seen&both),remaining=len(todo-seen))
    print(out);save(dest/'index.json',dict(out,hashes=hashes))
def traces(label,wid):
    common.z=V
    assert fh(V/'sources.json')==fh(W/'sources.json')==fh(Z/'sources.json')
    dest=V/(label+'-observed');dest.mkdir(exist_ok=False)
    exec(compile((Z/'trace_replay.py').read_text().replace("folder=z/'measurements'/ident[:16]",'folder=outpath'),'offline-traces','exec'),dict(outpath=dest))
    verified=rd(dest/'actual.json')
    assert verified['worker_sha256']==wid
    assert verified==dict(rd(W/'measurements'/worker_sha[:16]/'actual.json'),worker_sha256=wid)
    exec(compile((Z/'quantum-replay.py').read_text().replace("out=z/'quantum-replay'","out=outpath/'quantum-replay'"),'independent-entry','exec'),dict(outpath=dest))
if __name__=='__main__':
    label=sys.argv[1];a=release(label);wid=a['worker_sha256'];groups=sys.argv[3:] or ['survey'];action=sys.argv[2]
    if action=='past':past(label,wid)
    elif action=='traces':traces(label,wid)
    elif action=='validate':
        for group in groups:validate(label,wid,group)
    elif action in ('positive','repeat'):replay(label,wid,freshstages+[label+'-'+g for g in groups],action)
    else:raise ValueError(action)
    assert a==release(label)
