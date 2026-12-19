"""Pinned, read-only reference to the #3012 disjoint evidence. All new evidence goes in W."""
from pathlib import Path
import sys,os,collections,hashlib,csv,subprocess,json
W=Path(__file__).resolve().parent
Z=W.parent/'callx-coverage'
sys.path.insert(0,str(Z))
from common import rd,fh,sha,lines,save,q,worker,manifest,assets,canon,Counter,defaultdict,deque,struct
from image import Image,hosts
import image
import types
# Redirect only the immutable image input directory, not older ledger/evidence paths.
class Image(image.Image):
 __init__=types.FunctionType(image.Image.__init__.__code__,dict(vars(image),z=W))
summary=rd(Z/'final-verification.json');authority=rd(Z/'final/confirmed.json')
ledger_path=Z/'final/confirmed.jsonl'
assert summary['ledger_sha256']==authority['ledger_sha256']==fh(ledger_path)=='70c9a2e74a86e61cb7a7b59a650978cb9c2f1495d4960fe76d7824137ad462b3'
ledger={(r['sample'],r['slot']):r for r in lines(ledger_path)}
pending={k for k,row in ledger.items() if row['disposition']=='no_target_or_unreachable_evidence'}
programs=sorted({n for n,s in pending})
assert len(ledger)==7574 and len(pending)==3558 and len(programs)==66
merged=rd(Z/'merge.json')
verified=Z/merged['verified_folder']
if __name__=='__main__':
 import inputs
 assert fh(worker)==summary['worker_sha256']
 inputs.z=W;inputs.images()
 data=rd(verified/'entry-comparison.json')
 print('ELFs',len(manifest),'pending',len(pending),'same worker',fh(worker))
 for mode in data:
  print(mode,[(n,res['open_count'],sum(k==n for k,s in pending)) for n,res in sorted(data[mode].items(),key=lambda t:t[1]['open_count']) if not res['closed']][:17])
 save(W/'start.json',dict(previous_ledger=str(ledger_path),previous_sha=fh(ledger_path),total=len(ledger),open=len(pending),programs=len(programs),worker=fh(worker),worker_path=str(worker),candidate=merged['candidate'],commit=merged['commit'],tree=merged['tree']))
