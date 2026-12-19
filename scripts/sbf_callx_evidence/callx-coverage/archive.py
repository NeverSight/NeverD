"""Content-addressed evidence bundles. A restore verifies every requested member."""
from pathlib import Path
from collections import defaultdict
import hashlib,json,sys,tarfile
z=Path(__file__).resolve().parent
def fh(f):
 with Path(f).open('rb') as buf:return hashlib.file_digest(buf,'sha256').hexdigest()
def sha(buf):return hashlib.sha256(buf).hexdigest()
def rd(f):return json.loads(Path(f).read_bytes())
def save(f,v):Path(f).write_text(json.dumps(v,indent=2)+'\n')
def tree(rel):
 d=z/rel
 return [x for x in d.rglob('*') if x.is_file() and not x.is_symlink() and '.git' not in x.relative_to(d).parts and '__pycache__' not in x.relative_to(d).parts]
def fileset(group):
 if group=='raw':
    return [f for d in z.glob('run-*') if (d/'audit.json').is_file() for f in d.rglob('output.*.json') if f.is_file() and not f.is_symlink()]
 if group=='proofs':
    directories=('measurements','literal-rechecks','rechecks','static-walk','frontier','variants-frontier','signed-local','diagnostic','probe','comparison','audit-history',
                 'guided','guided-validation','guided-native','allocation-search','allocation-checks','wide-allocation','wide-checks','formatter-search','formatter-checks',
                 'rejoin-search','rejoin-checks','match-search','match-checks','revisit-search','revisit-checks','sibling-match-search','sibling-match-checks',
                 'trace-follow','trace-follow-validation','trace-follow-native','recontrol-search','recontrol-checks','nested-search','nested-checks','nested-match-search',
                 'nested-match-checks','final-rechecks','ledgers','final','quantum-replay')
    results=[f for d in directories for f in tree(d) if not f.name.startswith('neverd-sbf-corpus-')]
    for d in z.glob('run-*'):
       if (d/'audit.json').exists():results.extend(f for f in tree(d.relative_to(z)) if not f.name.startswith('output.') and f.suffix in ('.json','.jsonl','.csv','.log','.md'))
    return results+[f for f in z.iterdir() if f.is_file() and f.suffix in ('.log','.patch','.url','.commit','.cpp') and not f.name.startswith(('archive','retire','recovery-test','finish'))]+[z/name for name in ('sources.json','merge.json','REPORT.md','RECOVERY.md','independent-rechecks.json','shape-checks.json','additions-checked.json','integration-note.md','reference-entry.json')]
 if group=='previous-inputs':return [f for d in ('factories','alternate','callbacks','variants','nested') for f in tree(d)]
 if group=='scripts':return list(z.glob('*.py'))
 raise ValueError(group)
def manifest_path(group):return z/(group+'.index.json')
def verify(group,restore=None,selection=None):
 idx=rd(manifest_path(group));arc=z/idx['archive'];assert fh(arc)==idx['archive_sha256']
 expect={v['sha256']:v['size'] for v in idx['files'].values()};seen=set()
 savepaths=defaultdict(list)
 if restore:
    root=Path(restore).resolve()
    for n,meta in idx['files'].items():
       p=Path(n);assert not p.is_absolute() and '..' not in p.parts
       if selection is None or n==selection:savepaths[meta['sha256']].append(root/p)
    assert savepaths
 with tarfile.open(arc,'r|gz') as stream:
    for member in stream:
       digest=member.name;assert member.isfile() and digest not in seen and digest in expect and member.size==expect[digest]
       file=stream.extractfile(member)
       if digest in savepaths:
          b=file.read();assert sha(b)==digest
          for p in savepaths[digest]:
             p.parent.mkdir(parents=True,exist_ok=True)
             if p.exists():assert fh(p)==digest
             else:
                with p.open('xb') as wf:wf.write(b)
       else:assert hashlib.file_digest(file,'sha256').hexdigest()==digest
       seen.add(digest)
 assert seen==expect.keys()
 return idx
def package(group):
 idx=manifest_path(group);arc=z/(group+'.tar.gz')
 if not idx.exists():
    ff=sorted(set(fileset(group)));assert ff,group
    files={};unique={}
    for f in ff:
       assert f.is_file() and f.is_relative_to(z) and not f.is_symlink(),f
       hh=fh(f);files[str(f.relative_to(z))]=dict(sha256=hh,size=f.stat().st_size);unique.setdefault(hh,f)
    tmp=arc.with_suffix('.tmp')
    with tarfile.open(tmp,'w:gz',compresslevel=2) as tar:
       for hh,f in sorted(unique.items()):tar.add(f,arcname=hh,recursive=False)
    tmp.replace(arc);save(idx,dict(archive=arc.name,archive_sha256=fh(arc),bytes=arc.stat().st_size,logical_members=len(files),unique_verified=len(unique),expanded_bytes=sum(v['size'] for v in files.values()),files=files))
 out=verify(group);print(group,out['logical_members'],out['unique_verified'],out['bytes'],flush=True)
if __name__=='__main__':
 if sys.argv[1]=='restore':verify(sys.argv[2],sys.argv[3],sys.argv[4] if len(sys.argv)>4 else None)
 elif sys.argv[1]=='verify':
    for arg in sys.argv[2:]:print(arg,verify(arg)['unique_verified'])
 else:
    for arg in sys.argv[1:]:package(arg)
