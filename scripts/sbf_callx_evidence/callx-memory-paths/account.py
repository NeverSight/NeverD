"""Account by frozen image digest and slot. A missing result is not a negative result."""
from running import *
V=old
from copy import deepcopy
out=D/'final'
def rows(path):
    with path.open(newline='') as f:return list(csv.DictReader(f))
def emit(filename,values):
    with (out/filename).open('w',newline='') as stream:
        wr=csv.DictWriter(stream,fieldnames=list(values[0]));wr.writeheader();wr.writerows(values)
def rel(f):return os.path.relpath(f,out)
def failures():
    f0=V/'final/nonpass.csv';events=rows(f0)
    for r in events:
        f=f0.parent/r['receipt'];assert fh(f)==r['receipt_sha256']
        r['receipt']=rel(f.resolve())
    for batch in sorted(D.glob('run-*/all-requests.json')):
        for r in rd(batch):
            f=batch.parent/r['receipt'];assert fh(f)==r['receipt_sha']
            if r['status']=='passed':continue
            events.append(dict(run=batch.parent.name,mode=r['mode'],kind=r['kind'],sample=r['sample'],status=r['status'],seconds=r['seconds'],receipt=rel(f),receipt_sha256=fh(f)))
    if events:emit('nonpass.csv',events)
    return len(events)
def routes(label,wid):
    a=D/(label+'-positive');b=D/(label+'-repeat');ix=rd(a/'index.json')
    assert ix==rd(b/'index.json') and ix['worker']==wid and ix['baseline']==fh(source)
    proofs=[];chosen={}
    for n,digest in sorted(ix['hashes'].items()):
        path=a/(n+'.json')
        assert fh(path)==digest==fh(b/path.name)
        for index,row in enumerate(rd(path)['items']):
            s=row['slot'];k=n,s;target=row['target']
            assert k in todo and k not in chosen
            assert row['mode']=='static' and row['results'][0]['status']==0 and row['results'][0]['target']==target
            neg=row['results'][1:];assert len(neg)==1 and all(r['target']!=target for r in neg)
            f=D/row['source'];assert fh(f)==row['source_hash']==row['verification_hash']
            raw=next(y for y in rd(f)['hits'] if y['candidate']['site']==s)
            seq=raw['candidate']['path'];assert seq[-1]==s and sha(json.dumps(seq).encode())==row['path_hash']
            chosen[k]=dict(mode='static',target=target,stage=row['stage'],proof=row['source'],proof_sha256=fh(f),verification=str(path.relative_to(D)),verification_sha256=digest,record=index,path_sha256=row['path_hash'],steps=row['steps'],normal_returns=row['normal_returns'],negative_controls=len(neg),result_sha256=row['results'][0]['digest'])
            proofs.append(dict(program=n,sha256=manifest[n]['sha256'],slot=s,target=target,stage=row['stage'],steps=row['steps'],matched_calls=row['matched_calls'],normal_returns=row['normal_returns'],control=neg[0]['label'],control_status=neg[0]['status'],path_sha256=row['path_hash'],proof=rel(f),recheck=rel(path),index=index))
    assert len(proofs)==len(chosen)==ix['sites']
    assert len(proofs)==sum(ix['controls'].values())
    emit('proofs.csv',proofs)
    return chosen,{k:v for k,v in ix.items() if k!='hashes'}
def observed(label,wid):
    src=D/(label+'-observed')/'actual.json';doc=rd(src);record=doc.pop('results')
    assert len(record)==doc['unique']==981 and doc['worker_sha256']==wid and not doc['added']
    assert doc['records']==1572 and sum(r['steps'] for r in record)==16922366
    edges={(r['sample'],s,t) for r in record for s,t,*_ in r['observations']}
    previous={(r['program'],int(r['slot']),int(r['target'])) for r in rows(V/'final/observed.csv')}
    assert edges==previous and len(edges)==1592
    emit('observed.csv',[dict(program=n,sha256=manifest[n]['sha256'],slot=s,target=t) for n,s,t in sorted(edges)])
    by=defaultdict(list)
    for n,s,t in sorted(edges):by[n,s].append(t)
    assert len(by)==1073
    return by,doc
def entries(label,req,head):
    cert=rd(D/(label+'-observed')/'quantum-replay/replay.json')
    assert cert['current_head']==head and cert['program_sha256']==manifest['quantum']['sha256']
    exclude={('quantum',int(s)):'abort_does_not_return' for s in cert['unreachable']}
    bound={('quantum',int(s)):{'conditional':v} for s,v in cert['target_upper_bounds'].items()}
    details=[];closed=defaultdict(list)
    for mode in modes:
        for n in sorted(manifest):
            r=req[n,mode,E]
            f=D/('run-'+label)/r['receipt']
            assert r['status']=='passed' and fh(f)==r['receipt_sha']
            output=f.with_name('output.'+E+'.json');assert fh(output)==r['output']
            v=rd(output);assert v['closed']==(not v['open_transfers'])
            if v['closed']:
                closed[mode].append(n)
                for s in v['unreachable_slots']:
                    if mode=='default':exclude[n,s]='default'
                    else:assert exclude[n,s]=='default'
                for t in v['target_upper_bounds']:bound.setdefault((n,t['callx_slot']),{})[mode]=t['target_slots']
            details.append(dict(program=n,sha256=manifest[n]['sha256'],mode=mode,closed=v['closed'],open_transfers=len(v['open_transfers']),block_states=v['block_states'],excluded=len(v.get('unreachable_slots',[])),bounded=len(v.get('target_upper_bounds',[])),receipt=rel(f),receipt_sha256=fh(f)))
    assert len(exclude)==91 and len(bound)==5
    assert {k for k,r in ledger.items() if r['disposition']=='loader_unreachable'}==set(exclude)
    assert {k:r['loader_upper_bounds'] for k,r in ledger.items() if r['disposition']=='loader_target_upper_bound'}==bound
    emit('entry-status.csv',details)
    emit('entry-unreachable.csv',[dict(program=n,sha256=manifest[n]['sha256'],slot=s,contract=reason) for (n,s),reason in sorted(exclude.items())])
    emit('entry-bounds.csv',[dict(program=n,sha256=manifest[n]['sha256'],slot=s,upper_bound=json.dumps(v)) for (n,s),v in sorted(bound.items())])
    return exclude,bound,closed
def build(label):
    out.mkdir(exist_ok=True)
    root=D/('run-'+label);a=rd(root/'audit.json');ident=a['identity'];wid=ident['worker_sha256']
    assert len(ledger)==len({(manifest[n]['sha256'],s) for n,s in ledger})==7574
    req={(r['sample'],r['mode'],r['kind']):r for r in rd(root/'all-requests.json')}
    assert len(req)==288 and not a['different_outputs'] and wid==fh(worker)
    schedule=rd(D/'scope.json')
    assert schedule['worker']==wid
    groups=schedule['groups']
    scope=schedule['scope']
    nf=failures();new,proofs=routes(scope,wid);actual,measure=observed(label,wid);exclude,bound,closed=entries(label,req,ident['head'])
    prior=rd(D/(label+'-previous')/'index.json');assert prior['worker']==wid
    raw={(r['program'],int(r['callx_slot'])):r for r in rows(V/'final/all-sites.csv')}
    oldset={(r['program'],int(r['slot'])):r for r in rows(V/'final/all-4515.csv')}
    assert set(raw)==set(ledger) and len(oldset)==4515 and {k for k,v in oldset.items() if v['best_scope']=='pending'}==todo
    offered=defaultdict(Counter);screened=defaultdict(set)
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
    assert len(screened)==schedule['scalar_union']
    rejected=[]
    for n,s in sorted(set(offered)-set(new)):
        checks=rd(D/(scope+'-proofs')/(n+'.json'))
        outcomes=Counter(r['reason'] for r in checks['failed'] if r['site']==s)
        rejected.append(dict(program=n,sha256=manifest[n]['sha256'],slot=s,offered=sum(offered[n,s].values()),stages=';'.join(sorted(offered[n,s])),scalar_match=bool(screened.get((n,s))),worker_checks=json.dumps(outcomes)))
    if rejected:emit('rejected.csv',rejected)
    frozen=defaultdict(set);counts=Counter();required=Counter();frontier=Counter();by={n:Counter() for n in manifest}
    delta=[];remaining=[];allrows=[]
    with (out/'confirmed.jsonl').open('w') as stream:
        for k in sorted(ledger):
            n,s=k;p=by[n];p['total']+=1
            r=deepcopy(ledger[k]);old=raw[k]
            assert old['status']==r['disposition'] and r['sha256']==old['sha256']==manifest[n]['sha256']
            assert old['exclusion']==exclude.get(k,'') and sorted(int(t) for t in old['observed_targets'].split(';') if t)==actual.get(k,[])
            r['disposition_at_3033']=r['previous_disposition']=r['disposition']
            if 'coverage_routes' in r and not r.get('prior_route_base'):r['prior_route_base']='../callx-initializer-flow'
            for mode in modes:
                received=req[n,mode,K];status=received['status']
                if status=='passed':
                    status='with_target' if s in received['proved'] else 'without_target'
                    if status=='with_target':p[mode]+=1;frozen[mode].add(k)
                else:p[mode+'_missing']+=1
                r['fixed'][mode]=old[mode]=status
            if k in bound:p['bounded']+=1
            if k in exclude:p['excluded']+=1
            if k in actual:p['observed']+=1
            old['static_before']=old.pop('static_before') or old.pop('new_static_target','')
            old.pop('new_static_target',None)
            old['projected_before']=old.pop('projected_before') or old.pop('new_projected_target','')
            old.pop('new_projected_target',None);old['new_static_target']=''
            if k in todo:
                assert not (k in bound or k in exclude or k in actual or any(k in v for v in frozen.values()))
                reason=r['outstanding_proof'];assert old['needed']==reason
                if k in new:
                    claim=new[k];r['prior_outstanding_proof']=r.pop('outstanding_proof')
                    if 'new_premise_only' in r:r['previous_premise_only']=r.pop('new_premise_only')
                    r['prior_scope']=r['best_new_scope'];r['best_new_scope']='route_no_callback_assumption'
                    r['disposition']='only_scoped_no_loader_disposition';r['coverage_routes']=[claim]
                    oldset[k].update(round='memory-paths',best_scope=r['best_new_scope'],status=r['disposition'],needed='')
                    old.update(new_static_target=claim['target'],status=r['disposition'],needed='')
                    p['new_static']+=1
                    delta.append(dict(sample=n,sha256=r['sha256'],slot=s,mode='static',stage=claim['stage'],target=claim['target'],prior_gap=reason,needs_normal_return=bool(claim['normal_returns']),entry_frontier=front[k]['appearance']))
                else:
                    p['remaining']+=1;required[reason]+=1;frontier[front[k]['appearance']]+=1
                    remaining.append(dict(sample=n,sha256=r['sha256'],slot=s,proof_needed=reason,entry_frontier=front[k]['appearance'],local_schedules=sum(offered[k].values())))
            if k in oldset:assert oldset[k]['status']==r['disposition']
            counts[r['disposition']]+=1;allrows.append(old)
            stream.write(json.dumps(r,separators=(',',':'),ensure_ascii=False)+'\n')
    emit('all-sites.csv',allrows);emit('all-4515.csv',[v for k,v in sorted(oldset.items())])
    emit('new.csv',delta);emit('remaining.csv',remaining)
    emit('programs.csv',[dict(program=n,sha256=manifest[n]['sha256'],**{t:v[t] for t in ('total','default','conditional','default_missing','conditional_missing','observed','bounded','excluded','new_static','remaining')}) for n,v in sorted(by.items())])
    for scope,col in [('origins','sample'),('operands','sample'),('frontiers','program')]:
        filename='remaining-'+scope+'.csv';filtered=[r for r in rows(V/'final'/filename) if (r[col],int(r['slot'])) not in new]
        assert {(r[col],int(r['slot'])) for r in filtered}==todo-new.keys()
        emit(filename,filtered)
    assert len(remaining)==len(todo)-len(new) and sum(counts.values())==7574
    doc=dict(identity=ident,baseline=fh(source),ledger_sha256=fh(out/'confirmed.jsonl'),total=len(ledger),original_4515=Counter(r['best_scope'] for r in oldset.values()),new_count=len(delta),search=dict(checked=len(todo),suggested=len(rejected)+len(new),scalar_matched=len(screened),rejected=len(rejected),groups=groups),still_open=len(remaining),dispositions=counts,by_needed_proof=required,frontiers=frontier,static_proofs=proofs,prior_verified=prior['versions'],actual=measure,closed=closed,stats=a['stats'],all_failures=nf,completed=a['passed'],common_identical=a['common_identical'],overlap=len(frozen['default']&frozen['conditional']),files={f.name:fh(f) for f in out.glob('*.csv')})
    save(out/'confirmed.json',doc)
    print('verified',len(new),'open',len(remaining),'delta',proofs,'entry',closed,'scope',counts,'frontiers',frontier,'sha',doc['ledger_sha256'])
if __name__=='__main__':build(sys.argv[1])
