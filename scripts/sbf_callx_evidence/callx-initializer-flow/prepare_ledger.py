from pathlib import Path
d=Path(__file__).resolve().parent
s=(d.parent/'callx-origin-chains/ledger.py').read_text()
s=s.replace('from batch import *','from pinned_batch import *').replace('from progress import selected','from certification import groups')
s=s.replace('out=V/', 'out=D/').replace('f0=W/', 'f0=V/').replace('sorted(V.glob','sorted(D.glob')
s=s.replace("W/'final/", "V/'final/")
s=s.replace('V/(', 'D/(').replace('f=V/row', 'f=D/row').replace('path.relative_to(V)','path.relative_to(D)')
s=s.replace('output=f.with_name', 'output=f.with_name')
s=s.replace("root=V/", "root=D/").replace('before.items()', 'ledger.items()').replace('before[k]', 'ledger[k]').replace('in before)', 'in ledger)').replace('set(before)','set(ledger)').replace('len(before)', 'len(ledger)')
s=s.replace('W/\'final\'/filename', 'V/\'final\'/filename')
s=s[:s.index('    planned={')]+'''    offered=defaultdict(Counter);screened=defaultdict(set)
    for group,validated in groups.items():
        visited=set()
        for path in sorted((D/group).glob('*.json')):
            n=path.stem;doc=rd(path);sc=rd(D/validated/path.name)
            assert sc['sources'][group]==fh(path) and sc['previous']==doc['previous']==fh(source)
            assert doc['sha256']==sc['sha256']==manifest[n]['sha256'] and n==doc['sample']==sc['sample']
            for slot in doc['considered']:visited.add((n,slot))
            for c in doc['candidates']:offered[n,c['site']][group]+=1
            for check in sc['matches']:screened[n,check['candidate']['site']].add(group)
        assert visited==todo,(group,len(visited))
    assert set(new)<=screened.keys()<=offered.keys()<=todo
    rejected=[]
    for n,s in sorted(set(offered)-set(new)):
        checks=rd(D/(label+'-proofs')/(n+'.json'))
        outcomes=Counter(r['reason'] for r in checks['failed'] if r['site']==s)
        rejected.append(dict(program=n,sha256=manifest[n]['sha256'],slot=s,offered=sum(offered[n,s].values()),stages=';'.join(sorted(offered[n,s])),scalar_match=bool(screened.get((n,s))),worker_checks=json.dumps(outcomes)))
    if rejected:emit('rejected.csv',rejected)
''' + s[s.index('    frozen=defaultdict'):]
s=s.replace("r['disposition_at_3016']", "r['disposition_at_3020']").replace("r['prior_route_base']='../callx-matched-state'", "r['prior_route_base']='../callx-origin-chains'")
s=s.replace("old.pop('prior_static_target')","old.pop('static_before')").replace("old.pop('prior_projected_target')","old.pop('projected_before')")
s=s.replace("round='origin-chains'", "round='initializer-flow'").replace("local_schedules=planned[k]['choices']","local_schedules=sum(offered[k].values())")
s=s.replace('new_count=len(delta),','new_count=len(delta),search=dict(checked=len(todo),suggested=len(rejected)+len(new),scalar_matched=len(screened),rejected=len(rejected),groups=groups),')
s=s.replace("    emit('proofs.csv',proofs)","    assert len(proofs)==sum(ix['controls'].values())\n    emit('proofs.csv',proofs)")
s=s.replace("assert len(req)==288 and not a['different_outputs']","assert len(req)==288 and not a['different_outputs'] and wid==fh(worker)")
(d/'current_ledger.py').write_text(s)
