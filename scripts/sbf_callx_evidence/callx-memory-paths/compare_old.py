from checking import *
from concurrent.futures import ProcessPoolExecutor
import time
def one(n):
    dest=D/'old-route'
    f=dest/(n+'.json')
    if f.exists():return
    enable()
    po.worker=D/'baseline-worker'
    assert fh(po.worker)==baseline['worker_sha256']
    cs=[x['candidate'] for folder in groups for x in rd(D/folder/f.name)['matches']]
    if cs:im=Image(n);leaves=va.cursor_leaf(im)
    accepted=[];rejected=[];done=set()
    for c in sorted(cs,key=lambda c:len(c['path'])):
        s=c['site']
        if s in done:continue
        assert (n,s) in todo
        status,record=va.test_candidate(im,c,leaves,dest)
        obj=dict(site=s,path_hash=sha(json.dumps(c['path']).encode()),status=status)
        if status=='passed':
            done.add(s);accepted.append(dict(obj,full=record['full'],control=record['control']))
        else:rejected.append(dict(obj,why=record.get('full') if record else None))
    save(f,dict(previous=baseline['ledger_sha256'],worker=fh(po.worker),sample=n,accepted=accepted,rejected=rejected))
    if cs:print(n,len(cs),len(accepted),len(rejected),flush=True)
groups=['revisit-ok','numeric-ok']
if __name__=='__main__':
    (D/'old-route').mkdir(exist_ok=True)
    pending=set(names)
    with ProcessPoolExecutor(2) as pool:
        while pending:
            ready=[n for n in sorted(pending) if all((D/g/(n+'.json')).exists() for g in groups)]
            if ready:
                list(pool.map(one,ready));pending-=set(ready)
            else:time.sleep(8)
