"""Cross-check ledger keys and the disjoint classifications against native and trace receipts."""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
from pathlib import Path
import csv,json,hashlib,sys,collections,subprocess
d=Path(__file__).resolve().parent
v=d.parent/'callx-origin-chains'
q=Path(_SBF_NEVERD)
def rd(p):return json.loads(p.read_bytes())
def raw(p):
    with p.open(newline='') as f:return list(csv.DictReader(f))
def digest(p):
    with p.open('rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()
def rev(ref):return subprocess.check_output(['git','rev-parse',ref],cwd=q,text=True).strip()
def dump(p,obj):p.write_text(json.dumps(obj,ensure_ascii=False,indent=2)+'\n')
out=d/'final';run=d/'run-candidate'
def inspect():
    summary=rd(out/'confirmed.json')
    base=rd(v/'final-verification.json')
    assert summary['baseline']==digest(v/'final/confirmed.jsonl')==base['ledger_sha256']
    assert digest(out/'confirmed.jsonl')==summary['ledger_sha256']
    assert all(digest(out/f)==sig for f,sig in summary['files'].items())
    def index(rows):return {(r['sha256'],int(r.get('slot',r.get('callx_slot')))) for r in rows}
    a=raw(out/'all-sites.csv');rem=raw(out/'remaining.csv');new=raw(out/'new.csv')
    old=raw(v/'final/remaining.csv')
    assert len(a)==len(index(a))==7574
    assert len(rem)==len(index(rem))==summary['still_open'] and len(new)==len(index(new))==summary['new_count']
    assert not index(rem)&index(new) and index(rem)|index(new)==index(old)
    assert index(rem)==index([r for r in a if r['status']=='no_target_or_unreachable_evidence'])
    assert len(index(raw(out/'all-4515.csv')))==4515
    old4515=raw(out/'all-4515.csv')
    assert index(rem)==index([r for r in old4515 if r['best_scope']=='pending'])
    assert index(new)==index(raw(out/'proofs.csv'))
    assert index(raw(out/'entry-unreachable.csv'))==index(raw(v/'final/entry-unreachable.csv'))
    assert index(raw(out/'entry-bounds.csv'))==index(raw(v/'final/entry-bounds.csv'))
    assert not (index(raw(out/'entry-unreachable.csv')) & index(new))
    assert raw(out/'observed.csv')==raw(v/'final/observed.csv') and len(index(raw(out/'observed.csv')))==1073
    for label,count in [('candidate',477)]:
        assert f'100% tests passed, 0 tests failed out of {count}' in (d/(label+'-ctest.log')).read_text()
        assert 'Ran 43 tests' in (d/(label+'-python.log')).read_text() and '\nOK\n' in (d/(label+'-python.log')).read_text()
        assert 'check passed' in (d/(label+'-docs.log')).read_text()
    assert '0% tests passed, 2 tests failed out of 2' in (d/'red.log').read_text()
    assert '100% tests passed, 0 tests failed out of 2' in (d/'green.log').read_text()
    requests=rd(run/'all-requests.json');ident=summary['identity']
    assert len(requests)==len({(r['sample'],r['mode'],r['kind']) for r in requests})==288
    assert len(set(r['sha256'] for r in requests))==72
    assert digest(q/'unittests/sbf/corpus/solana-dex-2026-10-24.json')==ident['manifest_sha256']==base['manifest_sha256']
    assert digest(q/'build-callx/bin/neverd-sbf-corpus')==ident['worker_sha256']
    assert rev(ident['head']+'^{tree}')==ident['tree']
    assert rd(run/'audit.json')['identity']==ident
    for r in requests:
        assert digest(run/r['receipt'])==r['receipt_sha']
    for r in raw(out/'nonpass.csv'):
        assert digest(out/r['receipt'])==r['receipt_sha256']
    for mode in ('default','conditional'):
        v0=[r for r in requests if r['mode']==mode and r['kind']=='callx-contexts']
        numer={(r['sha256'],s) for r in v0 for s in r.get('proved',[])}
        assert numer==index([r for r in a if r[mode]=='with_target'])
        assert len(numer)==summary['stats'][mode]['with_target']
        assert sum(r['status']=='passed' for r in v0)==summary['stats'][mode]['callx-contexts:passed']
    scope=rd(d/'scope.json')['scope']
    for tag in ['positive','repeat']:
        doc=rd(d/(scope+'-'+tag)/'index.json')
        assert doc['worker']==ident['worker_sha256']
        for n,h in doc['hashes'].items():assert h==digest(d/(scope+'-'+tag)/(n+'.json'))
        assert doc['sites']==len(new)
    for f in raw(out/'proofs.csv'):
        r=rd(out/f['recheck'])['items'][int(f['index'])]
        assert int(f['slot'])==r['slot'] and f['path_sha256']==r['path_hash']
        assert r['source_hash']==digest(out/f['proof'])
        assert r['results'][0]['target']==int(f['target']) and r['results'][0]['status']==0
        assert len(r['results'])>=2 and all(a['target']!=int(f['target']) for a in r['results'][1:])
    if (d/'reference-checks').is_dir():
        records=list((d/'reference-checks').glob('*.json'))
        assert len(records)==66
        oldrows=[r for f in records for r in rd(f)['hits']]
    else:
        # Read the archived controls in memory when auditing the cleaned checkpoint.
        import tarfile
        idx=rd(d/'search.index.json')
        assert digest(d/idx['archive'])==idx['archive_sha256']
        ref=[v['sha256'] for k,v in idx['files'].items() if k.startswith('reference-checks/') and k.endswith('.json')]
        assert len(ref)==66
        with tarfile.open(d/idx['archive'],'r:gz') as tf:
            oldrows=[]
            for key in ref:
                b=tf.extractfile(key).read()
                assert hashlib.sha256(b).hexdigest()==key
                oldrows.extend(json.loads(b)['hits'])
    assert len(oldrows)==36
    return dict(proved=len(new),still_open=len(rem),evidenced=len(a)-len(rem),stronger=len(old)-len(rem),previous_worker_first_stage=len(oldrows),entry=len(raw(out/'entry-unreachable.csv')),actual=1073,actual_added=0,passed=summary['completed'],ledger_sha256=summary['ledger_sha256'],worker_sha256=ident['worker_sha256'],failures=rd(run/'audit.json')['failed'])
if __name__=='__main__':
    result=inspect();print(result)
    dump(d/'qualification.json',result)
