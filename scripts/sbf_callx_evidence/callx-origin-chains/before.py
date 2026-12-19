from pathlib import Path
import sys,types
V=Path(__file__).resolve().parent
W=V.parent/'callx-matched-state'
sys.path.insert(0,str(W))
from basis import *
import common,inputs,image
from qualify import git
start=rd(W/'final-verification.json')
worker_sha=start['worker_sha256']
source=W/'final/confirmed.jsonl'
assert start['ledger_sha256']==fh(source)=='f1ed866da9c6912b278542f9af5c935f1f1cce47754400a5ccde613a7016f085'
before={(r['sample'],r['slot']):r for r in lines(source)}
todo={k for k,r in before.items() if r['disposition']=='no_target_or_unreachable_evidence'}
front={(r['program'],int(r['slot'])):r for r in csv.DictReader(open(W/'final/remaining-frontiers.csv'))}
both={k for k,r in front.items() if r['appearance']=='both'}
assert len(before)==7574 and len(todo)==3421 and todo==front.keys() and len(both)==761
names=sorted({n for n,s in todo},key=lambda n:(-sum(x==n for x,_ in both),n))
class Image(image.Image):
 __init__=types.FunctionType(image.Image.__init__.__code__,dict(vars(image),z=V))
def identity():
 assert fh(worker)==worker_sha and git('rev-parse','HEAD')==start['commit'] and git('rev-parse','HEAD^{tree}')==start['tree']
 assert not git('status','--porcelain')
if __name__=='__main__':
 identity()
 inputs.z=V;inputs.images()
 assert len(list((V/'images').iterdir()))==72
 for keys in (both,todo-both):
    print(len(keys),Counter((before[k]['origin_audit'].get('field_offset'),before[k]['origin_audit'].get('receiver',{}).get('stop')) for k in keys).most_common(10))
    print(Counter((r['field_byte'],r['dereference_offsets'],r['reg'],bool(r['direct_callers'])) for r in csv.DictReader(open(W/'final/remaining-origins.csv')) if (r['sample'],int(r['slot'])) in keys).most_common(17))
 print('identities',start['commit'],worker_sha,len(names))
 save(V/'start.json',dict(baseline=fh(source),head=start['commit'],tree=start['tree'],worker=worker_sha,open=len(todo),programs=len(names),frontier=len(both)))
