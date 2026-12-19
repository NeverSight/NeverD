import current_ledger as l
from initflow import *
import tempfile
wid=fh(worker);schedule=rd(D/'scope.json')
assert schedule['worker']==wid==rd(D/'cli-validation.json')['worker']
with tempfile.TemporaryDirectory(dir=D) as t:
    l.out=Path(t)
    selected,idx=l.routes(schedule['scope'],wid)
    recorded,actual=l.observed('candidate',wid)
    assert selected.keys()<=todo and set(recorded).isdisjoint(selected)
    print('new',len(selected),'recorded',len(recorded),'new trace sites',actual['added'])
    print('new causes',Counter(ledger[k]['outstanding_proof'] for k in selected))
    print('still open',len(todo-set(selected)),Counter(front[k]['appearance'] for k in todo-set(selected)))
    stats=Counter()
    for group,sub in schedule['groups'].items():
        keys=set()
        for f in (D/group).glob('*.json'):
            n=f.stem;rec=rd(f);check=rd(D/sub/f.name)
            assert check['sources'][group]==fh(f) and check['previous']==rec['previous']==fh(source)
            assert rec['sha256']==check['sha256']==manifest[n]['sha256'] and n==rec['sample']==check['sample']
            keys.update((n,s) for s in rec['considered'])
            for c in rec['candidates']:stats[n,c['site']]+=1
        assert keys==todo
    print('proposals',len(stats),sum(stats.values()),'not accepted',len(stats)-len(selected))
    for f in sorted((D/(schedule['scope']+'-proofs')).glob('*.json')):
        rec=rd(f)
        assert rec['worker']==wid and rec['previous']==baseline['ledger_sha256']
        for item in rec['hits']:
            for command in [r['command'] for r in (item['full'],item['control'])]:
                assert command[0]==str(worker) and '--kind=callx-route' in command
                assert not any(v.startswith(('--trace-','--origin-','--assume-')) for v in command)
print('All local route and trace checks passed')
