"""Pinned release audit for the 72 image corpus."""
from entry import *
old=D
D=E
baseline=prior
source=old/'final/confirmed.jsonl'
ledger=allrows
import batch as preceding
from common import cache
import time
K,E,modes,flags=preceding.K,preceding.E,preceding.modes,preceding.flags
prior=rd(old/'run-candidate/identity.json')
previous={(r['sample'],r['mode'],r['kind']):r for r in rd(old/'run-candidate/all-requests.json')}
def release(label):
    head,tree,parent,*_=(D/(label+'.commit')).read_text().split()
    assert git('rev-parse','HEAD')==head and git('rev-parse','HEAD^{tree}')==tree and not git('status','--porcelain')
    changes=git('diff','--name-only',baseline['commit'],'HEAD','--','include/neverd/sbf','lib/sbf','tools/neverd-sbf-corpus','scripts/run_sbf_corpus.py','unittests/sbf').splitlines()
    assert changes==rd(D/'approved-sbf-files.json'),changes
    wid=(D/(label+'.worker')).read_text().split()[0]
    assert fh(worker)==wid and rd(q/'build-callx/neverd-build-receipt.json')['status']=='success'
    assert fh(q/'unittests/sbf/corpus/solana-dex-2026-10-24.json')==prior['manifest_sha256']==baseline['manifest_sha256']
    assert prior['budgets']==dict(timeout_seconds_per_request=60.0,sampled_rss_bytes_per_request=8589934592,rss_scope='owned_process_group_sum',jobs=2,output_bytes=536870912,scratch_flow_bytes=8388608)
    return dict(head=head,tree=tree,parent=parent,worker_sha256=wid,manifest_sha256=prior['manifest_sha256'],budgets=prior['budgets'])
def check(root):
    ident=rd(root/'identity.json');result=[];metrics={};new=[];failed=[];common=0;changed=[]
    for mode in modes:
        directory=root/mode
        obj=rd(directory/'report.json');i=obj['identity']
        assert all(i[k]==ident[k] for k in ['worker_sha256','manifest_sha256','budgets','head'])
        assert i['source_changes']=={} and i['expected_artifacts']==len(obj['artifacts'])==len(manifest)==72
        assert {r['name'] for r in obj['artifacts']}==set(manifest)
        counts=Counter()
        for row in obj['artifacts']:
            n=row['name'];f=directory/n/'result.json';assert rd(f)==row
            assert row['integrity']=='passed' and row['sha256']==manifest[n]['sha256']==fh(assets[n])
            assert set(row['requests'])=={K,E}
            sites={s for m,s in before if m==n}
            for kind,req in row['requests'].items():
                cmd=req['command'];st=req['process_state'];counts[kind+':'+st]+=1
                assert cmd[0]==str(worker) and cmd[1]==str(assets[n])
                assert {'--kind='+kind,'--max-input-bytes=67108864','--max-output-bytes=536870912','--scratch-flow-bytes=8388608'}<=set(cmd)
                conditions=[x for x in cmd if x.startswith('--assume-')]
                assert conditions==([] if mode=='default' else flags if kind==K else flags[2:])
                rec=dict(sample=n,sha256=row['sha256'],mode=mode,kind=kind,status=st,seconds=req['elapsed_seconds'],rss=req['peak_sampled_rss_bytes'],receipt=str(f.relative_to(root)),receipt_sha=fh(f))
                result.append(rec);prior=previous[n,mode,kind];rec['before']=prior['status']
                if st!='passed':
                    failed.append(rec);continue
                path=directory/n/('output.'+kind+'.json')
                assert fh(path)==req['output_sha256'];rec['output']=fh(path)
                stage=req['stages'][kind];assert stage['state']=='passed'
                if prior['status']=='passed':
                    if prior['output']==rec['output']:common+=1
                    else:changed.append([n,mode,kind])
                else:new.append([n,mode,kind])
                val=rd(path);details=stage['details']
                if kind==K:
                    rs=val['callx_sites'];assert {r['callx_slot'] for r in rs}==sites and len(rs)==len(sites)
                    proof={r['callx_slot'] for r in rs if r['conditional_target_sets'] or r['conditional_target_slots']}
                    assert len(proof)==details['site_coverage']['with_target'] and len(rs)==details['site_coverage']['sites']
                    assert not {(n,s) for s in proof}&todo or prior['status']!='passed'
                    rec['proved']=sorted(proof)
                    counts['measured_sites']+=len(sites);counts['with_target']+=len(proof)
                else:
                    assert val['assume_never_returning_syscalls']==(mode=='conditional')
                    assert val['closed']==details['closed']==(not val['open_transfers'])
                    dead=set(val.get('unreachable_slots',[]));bounded={r['callx_slot'] for r in val.get('target_upper_bounds',[])}
                    assert len(dead)==details['proven_unreachable'] and not dead&bounded
                    if val['closed']:assert dead|bounded==sites
                    else:assert not dead and not bounded
                    counts['closed']+=val['closed'];counts['excluded']+=len(dead);counts['bounded']+=len(bounded)
        metrics[mode]=counts
    assert len(result)==len({(r['sample'],r['mode'],r['kind']) for r in result})==288
    audit=dict(identity=ident,stats=metrics,passed=288-len(failed),failed=failed,common_identical=common,different_outputs=changed,recovered_requests=new)
    save(root/'all-requests.json',result);save(root/'audit.json',audit)
    print(metrics,common,changed,new,[(r['mode'],r['kind'],r['sample'],r['status']) for r in failed],flush=True)
    assert not changed
    rep=(root/'coverage.md').read_text()
    for m in modes:
        counts=metrics[m]
        assert f"{counts['with_target']}/7574" in rep
    errors=list(csv.DictReader((root/'coverage.failures.csv').open()))
    assert len(errors)==len(failed)
    assert sorted((r['artifact'],r['stage'],r['state']) for r in errors)==sorted((r['sample'],r['kind'],r['status']) for r in failed)
def run(label):
    ident=release(label);root=D/('run-'+label)
    root.mkdir(exist_ok=False)
    save(root/'identity.json',ident)
    for mode in modes:
        cmd=[sys.executable,'-B','scripts/run_sbf_corpus.py','--cache',cache,'--worker',worker,'--output',root/mode,'--kinds',E,K,'--timeout','60','--memory-bytes','8589934592','--jobs','2','--scratch-flow-bytes','8388608','--retain-sources']
        if mode=='conditional':cmd.extend(flags)
        print(time.strftime('%H:%M:%S'),mode,flush=True)
        with (root/(mode+'.log')).open('wb') as log:subprocess.run(cmd,cwd=q,stdout=log,stderr=subprocess.STDOUT,check=True)
    subprocess.run([sys.executable,'-B','scripts/summarize_sbf_corpus.py','--callx-contracts','--before',root/'default/report.json','--after',root/'conditional/report.json','--output',root/'coverage.md'],cwd=q,check=True)
    assert ident==release(label)
    check(root)
if __name__=='__main__':
    if sys.argv[1]=='check':check(D/('run-'+sys.argv[2]))
    else:run(sys.argv[1])
