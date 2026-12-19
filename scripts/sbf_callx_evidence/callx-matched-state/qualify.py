"""Re-run all four cohorts with the original resource observer; never replace an unsuccessful row."""
from basis import *
from common import cache
import time
def git(*args):
    return subprocess.check_output(['git',*args],cwd=q,text=True).strip()
def launch(label,args,folder):
    print(label,time.strftime('%H:%M:%S'),flush=True)
    with (folder/(label+'.log')).open('wb') as log:
        subprocess.run(list(map(str,args)),cwd=q,stdout=log,stderr=subprocess.STDOUT,check=True)
def check(root):
    identity=rd(root/'identity.json')
    assert identity['worker_sha256']==fh(worker)
    assert identity['manifest_sha256']==fh(q/'unittests/sbf/corpus/solana-dex-2026-10-24.json')
    results=[];stats={};failures=[];changed=[];common=0
    for kind in ('callx-entry-closure','callx-contexts'):
        for mode in ('default','conditional'):
            ctx=kind=='callx-contexts'
            sub=Path('static-final')/(mode+'-all72') if ctx else Path('entry-'+mode+'-all72')
            folder=root/sub
            r=rd(folder/'report.json')
            ref=rd(verified/sub/'report.json')
            for k in ['budgets','head','worker_sha256','manifest_sha256']:assert r['identity'][k]==identity[k],k
            assert r['identity']['budgets']==ref['identity']['budgets']
            assert len(r['artifacts'])==72 and {a['name'] for a in r['artifacts']}==set(manifest)
            baseline={x['name']:x['requests'][kind] for x in ref['artifacts']}
            counts=Counter();states=Counter()
            for row in r['artifacts']:
                n=row['name'];req=row['requests'][kind];flags=req['command'];state=req['process_state'];states[state]+=1
                slots={s for a,s in ledger if a==n}
                assert row['integrity']=='passed' and row['sha256']==manifest[n]['sha256']==fh(assets[n])
                assert set(['--kind='+kind,'--scratch-flow-bytes=8388608','--max-input-bytes=67108864','--max-output-bytes=536870912'])<=set(flags)
                assert ('--assume-never-returning-syscalls' in flags)==(mode=='conditional')
                for k in ['--assume-zero-heap-word','--assume-valid-contiguous-input']:assert (k in flags)==(mode=='conditional' and ctx)
                path=folder/n/'result.json'
                t=dict(kind=kind,mode=mode,sample=n,sha256=row['sha256'],status=state,seconds=req['elapsed_seconds'],rss=req['peak_sampled_rss_bytes'],receipt=str(path.relative_to(root)),receipt_sha=fh(path),before=baseline[n]['process_state'])
                results.append(t)
                if state!='passed':
                    failures.append(t);continue
                output=folder/n/('output.'+kind+'.json')
                t['output']=fh(output);assert t['output']==req['output_sha256']
                if t['before']=='passed':
                    if t['output']==baseline[n]['output_sha256']:common+=1
                    else:changed.append(t)
                elif ctx and n=='lifinity-v1' and mode=='conditional':
                    prior=rd(Z/'run-b639ff2dfe06'/sub/n/'result.json')['requests'][kind]
                    assert prior['process_state']=='passed' and t['output']==prior['output_sha256']
                obj=rd(output)
                if ctx:
                    rows=obj['callx_sites'];assert {x['callx_slot'] for x in rows}==slots and len(rows)==len(slots)
                    proof={x['callx_slot'] for x in rows if x['conditional_target_sets'] or x['conditional_target_slots']}
                    assert not {s for s in proof if (n,s) in pending}
                    t['proved']=sorted(proof)
                    counts['with_target']+=len(proof);counts['denominator']+=len(slots)
                else:
                    assert obj['closed']==(not obj['open_transfers'])
                    counts['closed']+=obj['closed']
                    if obj['closed']:
                        assert all(ledger[n,s]['disposition']=='loader_unreachable' for s in obj['unreachable_slots'])
                        counts['excluded']+=len(obj['unreachable_slots']);counts['bounded']+=len(obj['target_upper_bounds'])
                    else:assert not obj.get('unreachable_slots') and not obj.get('target_upper_bounds')
            stats[kind+'-'+mode]=dict(counts=counts,states=states)
    assert len(results)==288 and len({(x['sample'],x['kind'],x['mode']) for x in results})==288
    audit=dict(identity=identity,stats=stats,passed=288-len(failures),identical=common,changed=changed,failed=failures)
    save(root/'all-requests.json',results);save(root/'audit.json',audit)
    print(stats,common,'changed',len(changed),'nonpass',[(x['sample'],x['status']) for x in failures],flush=True)
    assert not changed
def run(root):
    root=Path(root).resolve();head=git('rev-parse','HEAD')
    assert not git('status','--porcelain')
    root.mkdir(exist_ok=False)
    old=rd(verified/'identity.json')
    ident=dict(head=head,tree=git('rev-parse','HEAD^{tree}'),worker_sha256=fh(worker),manifest_sha256=fh(q/'unittests/sbf/corpus/solana-dex-2026-10-24.json'),budgets=old['budgets'])
    assert ident['manifest_sha256']==old['manifest_sha256']
    save(root/'identity.json',ident)
    assert rd(q/'build-callx/neverd-build-receipt.json')['status']=='success'
    for mode in ('default','conditional'):
        tag='entry-'+mode+'-all72'
        args=[sys.executable,'scripts/run_sbf_corpus.py','--cache',cache,'--worker',worker,'--output',root/tag,'--kinds','callx-entry-closure','--timeout','60','--memory-bytes','8589934592','--jobs','2','--retain-sources','--scratch-flow-bytes','8388608']
        if mode=='conditional':args.append('--assume-never-returning-syscalls')
        launch(tag,args,root)
    launch('fixed-budgets',[sys.executable,W.parent.parent/'run-final-original-budgets-dec02.py',q,root/'static-final',worker],root)
    assert head==git('rev-parse','HEAD') and not git('status','--porcelain')
    check(root)
if __name__=='__main__':
    if sys.argv[1]=='check':check(Path(sys.argv[2]))
    else:run(sys.argv[1])
