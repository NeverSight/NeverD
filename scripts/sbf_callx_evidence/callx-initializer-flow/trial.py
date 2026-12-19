from equality import *
def one(n):
    dest=D/'reference-checks';f=dest/(n+'.json')
    if f.exists():return
    data=rd(D/'screened'/f.name)
    assert data['previous']==baseline['ledger_sha256'] and data['sample']==n
    assert fh(worker)==baseline['worker_sha256']
    if data['matches']:im=Image(n);leaves=va.cursor_leaf(im)
    seen=set();stats=Counter();hits=[];bad=[]
    po.z=D
    for row in data['matches']:
        c=row['candidate'];s=c['site']
        if s in seen:continue
        kind,o=va.test_candidate(im,c,leaves,dest)
        stats[kind]+=1
        if kind=='passed':hits.append(o);seen.add(s)
        elif o:bad.append(o)
    save(f,dict(sample=n,stats=stats,hits=hits,failed=bad,worker=fh(worker)))
    if stats:print(n,dict(stats),flush=True)
if __name__=='__main__':
    (D/'reference-checks').mkdir(exist_ok=True)
    with ProcessPoolExecutor(2) as pool:list(pool.map(one,names))
