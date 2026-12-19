"""Local recovery of frozen inputs and per-file content-addressed evidence."""
from frozen import *
import tempfile
archive.z=D
def selection(group):
    if group=='raw':
        return [p for run in D.glob('run-*/all-requests.json') for p in run.parent.rglob('output.*.json') if p.is_file()]
    if group=='search':
        trees=['continue','parents','orders','screened','order-screen','parent-screen','reference-checks','frontier','frontier-screen']
        files=[p for d in trees for p in archive.tree(d)]
        return files+list(D.glob('*-observed/verified/traces/*/*.json'))+[D/'decision-orders.json']+list(D.glob('profile?.txt'))
    if group=='receipts':
        keep=['final','original','corrected']
        keep+=[p.name for p in D.iterdir() if p.is_dir() and (p.name.startswith('run-') or p.name.endswith(('-proofs','-positive','-repeat','-previous','-observed')))]
        return [f for d in keep for f in archive.tree(d) if 'verified' not in f.relative_to(D).parts and not f.name.startswith('output.')]+[p for p in D.iterdir() if p.is_file() and p.suffix in ('.json','.log','.commit','.worker','.patch','.url','.md','.csv','.out') and not p.name.endswith('.index.json') and not p.name.startswith(('archive','clean','preserve','retire','final-verification','REPORT','RECOVERY'))]
    if group=='scripts':return list(D.glob('*.py'))+list(D.glob('*.sh'))+[D/'proof_reference.txt',D/'progress.py.local']
    raise ValueError(group)
archive.fileset=selection
def pack(group):
    archive.package(group)
    ix=archive.verify(group)
    with tempfile.TemporaryDirectory(dir=D) as root:
        f=next(iter(ix['files']))
        archive.verify(group,root,f)
        assert fh(Path(root)/f)==ix['files'][f]['sha256']
    print('verified restored file',group,f,flush=True)
def retire():
    assert (D/'final/confirmed.json').exists() and (D/'merge.json').exists()
    assert not (D/'cleanup.json').exists()
    info={};plan={}
    for g in ['raw','search','receipts','scripts']:
        obj=archive.verify(g)
        info[g]=dict(index=fh(D/(g+'.index.json')),archive=obj['archive_sha256'],bytes=obj['bytes'],files=obj['logical_members'])
        for k,meta in obj['files'].items():
            p=D/k
            assert p.is_file() and not p.is_symlink() and fh(p)==meta['sha256'] and p.stat().st_size==meta['size'],k
            if g in ('raw','search'):plan[k]=dict(meta,restore=g)
    for k,meta in originals().items():
        plan[k]=dict(meta,restore='frozen')
    save(D/'cleanup-plan.json',dict(archives=info,frozen_index=fh(W/'verified-inputs.json'),sources=fh(D/'sources.json'),items=plan))
    total=0;parents=set()
    for key,meta in plan.items():
        p=D/key
        assert p.resolve().is_relative_to(D) and p.is_file() and not p.is_symlink()
        assert p.stat().st_size==meta['size'] and fh(p)==meta['sha256']
        total+=p.stat().st_size
        parents.update(a for a in p.parents if a!=D and a.is_relative_to(D))
        p.unlink()
    for p in sorted(parents,key=lambda p:-len(p.parts)):
        if not p.is_symlink() and p.is_dir() and not any(p.iterdir()):p.rmdir()
    assert not any((D/k).exists() for k in plan)
    save(D/'cleanup.json',dict(plan_sha256=fh(D/'cleanup-plan.json'),removed_bytes=total,removed_files=len(plan),archives=info,kept=['active build-callx','frozen asset cache','previous rounds and current diagnostic logs','new ledger, evidence and timeout receipts','patch and inverse patch'],topic='codex/sbf-callx-path-equality',branch_status=(D/'branch-cleanup.log').read_text()))
    print('retired',len(plan),total)
if __name__=='__main__':
    if sys.argv[1]=='pack':
        for g in sys.argv[2:]:pack(g)
    elif sys.argv[1]=='check':
        for g in sys.argv[2:]:print(g,archive.verify(g)['unique_verified'])
    elif sys.argv[1]=='restore':
        archive.verify(sys.argv[2],sys.argv[3],sys.argv[4] if len(sys.argv)>4 else None)
    elif sys.argv[1]=='retire':retire()
    elif sys.argv[1]=='restore-inputs':originals(True)
