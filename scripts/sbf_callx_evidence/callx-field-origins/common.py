import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
from pathlib import Path
from collections import defaultdict,Counter,deque
import hashlib,json,sys,os,tarfile,struct,subprocess
z=Path(__file__).resolve().parent
a=Path(os.environ.get('NEVERD_FIELD_HISTORY_ROOT',z.parent));h=a/'callx-successors';d=a/'fixed-input-witnesses';p=a/'shared-return-queries/release'
m=Path(os.environ.get('NEVERD_SBF_EVIDENCE_MAIN',_SBF_NEVERD))
q=Path(os.environ.get('NEVERD_FIELD_ORIGIN_REPO',_SBF_NEVERD))
worker=Path(os.environ.get('NEVERD_FIELD_ORIGIN_WORKER',q/'build-callx/bin/neverd-sbf-corpus'))
def rd(f):return json.loads(Path(f).read_bytes())
def sha(b):return hashlib.sha256(b).hexdigest()
def fh(f):
 with Path(f).open('rb') as buf:return hashlib.file_digest(buf,'sha256').hexdigest()
def save(f,v):Path(f).write_text(json.dumps(v,indent=2)+'\n')
def lines(f):return [json.loads(x) for x in Path(f).read_bytes().splitlines()]
manifest={j['name']:j for j in rd(m/'unittests/sbf/corpus/solana-dex-2026-10-24.json')['artifacts']}
canon=rd(p/'canonical-images.json')['samples']
cache=Path(os.environ.get('NEVERD_FROZEN_ASSET_DIR',m/'build-sbf-corpus-planning/assets'))
assets={n:cache/r['file'] for n,r in manifest.items()}
ledger={(r['sample'],r['slot']):r for r in lines(h/'site-dispositions.jsonl')}
left={k for k,r in ledger.items() if r['disposition']=='no_target_or_unreachable_evidence'}
traces=rd(h/'prior-worker-traces.json')+rd(h/'new-worker-traces.json')
assert len(ledger)==7574 and len(left)==5340 and len(traces)==401 and fh(h/'site-dispositions.jsonl')==rd(h/'final-verification.json')['ledger_sha256']
def materialize():
 (z/'inputs').mkdir(exist_ok=True)
 required={r['file']:r['regs_sha256'] for r in traces}
 for tag,base,pre in [('bank-captures',h,''),('recorded-traces',d,'earlier/'),('supplement',d,'earlier/')]:
  idx=rd(base/(tag+'.index.json'));arch=base/idx['archive'];assert fh(arch)==idx['archive_sha256']
  with tarfile.open(arch,'r|gz') as stream:
   for item in stream:
    rel=pre+item.name
    if rel not in required:continue
    data=stream.extractfile(item).read()
    assert sha(data)==required.pop(rel)==idx['files'][item.name]['sha256']
    full=z/'inputs'/rel;full.parent.mkdir(parents=True,exist_ok=True);full.write_bytes(data)
 assert not required
 arch=a/'normal-call-bindings/canonical-captures.tar.gz';index=rd(arch.with_suffix('').with_suffix('.index.json'))
 assert fh(arch)==index['archive_sha256']
 names=set(manifest)
 with tarfile.open(arch,'r|gz') as stream:
  for item in stream:
   if not item.isfile():continue
   n=Path(item.name).name
   if n not in names:continue
   data=stream.extractfile(item).read()
   assert sha(data)==canon[n]['capture']==index['verified_decompressed_members'][item.name]['sha256']
   full=z/'images'/n;full.parent.mkdir(exist_ok=True);full.write_bytes(data);names.remove(n)
 assert not names,names
 for n,r in manifest.items():assert fh(assets[n])==r['sha256']
 print('verified inputs: 72 images, 401 completed prior trace checks, 5340 remaining sites')
if __name__=='__main__':materialize()
