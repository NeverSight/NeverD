import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
from pathlib import Path
from collections import Counter,defaultdict,deque
import hashlib,json,os,struct,subprocess,sys,tarfile
z=Path(__file__).resolve().parent
a=z.parent
e=a/'callx-receiver-evidence'
p=a/'callx-field-origins'
h=a/'callx-successors'
d=a/'fixed-input-witnesses'
m=Path(_SBF_NEVERD)
q=Path(os.environ.get('NEVERD_RECEIVER_REPO',_SBF_NEVERD))
worker=Path(os.environ.get('NEVERD_RECEIVER_WORKER',q/'build-callx/bin/neverd-sbf-corpus'))
cache=m/'build-sbf-corpus-planning/assets'
def rd(f):return json.loads(Path(f).read_bytes())
def sha(b):return hashlib.sha256(b).hexdigest()
def fh(f):
 with Path(f).open('rb') as stream:return hashlib.file_digest(stream,'sha256').hexdigest()
def save(f,o):
 f=Path(f);f.parent.mkdir(exist_ok=True,parents=True);tmp=f.with_suffix(f.suffix+'.part');tmp.write_text(json.dumps(o,indent=2,ensure_ascii=False)+'\n');tmp.replace(f)
def lines(f):return [json.loads(r) for r in Path(f).read_bytes().splitlines()]
manifest={r['name']:r for r in rd(m/'unittests/sbf/corpus/solana-dex-2026-10-24.json')['artifacts']}
canon=rd(a/'shared-return-queries/release/canonical-images.json')['samples']
prev=a/'callx-object-paths'
ledger={(r['sample'],r['slot']):r for r in lines(prev/'confirmed.jsonl')}
left={k for k,r in ledger.items() if r['disposition']=='no_target_or_unreachable_evidence'}
records=rd(prev/'traces-prior-worker.json')+rd(prev/'traces-new-worker.json')
assert len(manifest)==72 and len(left)==4395 and len(records)==1572 and len(ledger)==7574 and fh(prev/'confirmed.jsonl')==rd(prev/'final-verification.json')['ledger_sha256']
assert fh(q/'unittests/sbf/corpus/solana-dex-2026-10-24.json')==fh(m/'unittests/sbf/corpus/solana-dex-2026-10-24.json')==rd(prev/'final-verification.json')['manifest_sha256']
base=(z/'baseline.commit').read_text().strip()
assets={n:cache/r['file'] for n,r in manifest.items()}
