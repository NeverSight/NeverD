import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
from pathlib import Path
from collections import Counter,defaultdict
import hashlib,json,sys,struct,tarfile,os,re,subprocess,shutil
h=Path(__file__).resolve().parent
a=h.parent
d=a/'fixed-input-witnesses'
p=a/'shared-return-queries/release'
m=Path(os.environ.get('NEVERD_CALLX_MAIN',_SBF_NEVERD))
checkout=Path(_SBF_NEVERD)
q=Path(os.environ.get('NEVERD_CALLX_REPO',checkout if checkout.is_dir() else m))
worker=Path(os.environ.get('NEVERD_CALLX_WORKER',q/'build-callx/bin/neverd-sbf-corpus'))
rd=lambda f:json.loads(Path(f).read_bytes())
def save(f,v):
    Path(f).write_text(json.dumps(v,indent=2)+'\n')
def sha(b):return hashlib.sha256(b).hexdigest()
def fh(f):
    with Path(f).open('rb') as stream:return hashlib.file_digest(stream,'sha256').hexdigest()
manifest={x['name']:x for x in rd(q/'unittests/sbf/corpus/solana-dex-2026-10-24.json')['artifacts']}
assets={x['name']:Path(x['requests']['callx-contexts']['command'][1]) for x in rd(p/'default-all72/report.json')['artifacts']}
if cache:=os.environ.get('NEVERD_CALLX_CACHE'):
    assets={n:Path(cache)/r['file'] for n,r in manifest.items()}
baseline={(r['sample'],r['slot']):r for r in map(json.loads,(d/'site-dispositions.jsonl').open())}
oldopen={k for k,r in baseline.items() if r['disposition']=='no_target_or_unreachable_evidence'}
assert len(manifest)==len(assets)==72 and len(oldopen)==5772
canon=rd(p/'canonical-images.json')['samples']
def padded(n):
    dest=h/'onchain'/f'{n}.so'
    if not dest.exists():
        b=assets[n].read_bytes();r=manifest[n];assert sha(b)==r['sha256']
        b+=bytes(r['onchain_size']-len(b));assert sha(b)==r['onchain_sha256']
        dest.parent.mkdir(exist_ok=True);dest.write_bytes(b)
    assert fh(dest)==manifest[n]['onchain_sha256'];return dest
