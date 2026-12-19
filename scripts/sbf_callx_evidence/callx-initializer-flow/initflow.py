from pathlib import Path
import sys,types
D=Path(__file__).resolve().parent
sys.path.insert(0,str(D.parent/'callx-origin-chains'))
from before import *
baseline=rd(V/'final-verification.json')
source=V/'final/confirmed.jsonl'
assert fh(source)==baseline['ledger_sha256']=='22a3d945387d5d0a1edc96fa9346e167fcfa078d525583830eea7b84e5393fba'
ledger={(r['sample'],r['slot']):r for r in lines(source)}
todo={k for k,r in ledger.items() if r['disposition']=='no_target_or_unreachable_evidence'}
assert len(todo)==3144 and len(ledger)==7574
both=both&todo
names=sorted({n for n,s in todo},key=lambda n:(-sum(x==n for x,_ in both),n))
class Image(image.Image):
 __init__=types.FunctionType(image.Image.__init__.__code__,dict(vars(image),z=D))
def identity():
 assert fh(worker)==baseline['worker_sha256'] and git('rev-parse','HEAD')==baseline['commit'] and git('rev-parse','HEAD^{tree}')==baseline['tree']
 assert not git('status','--porcelain')
if __name__=='__main__':
 identity();inputs.z=D; inputs.images()
 print(len(names),len(both),len(todo));print(Counter(n for n,s in todo).most_common(20))
 print(Counter((r['field_byte'],r['dereference_offsets'],r['reg'],bool(r['direct_callers'])) for r in csv.DictReader(open(W/'final/remaining-origins.csv')) if (r['sample'],int(r['slot'])) in todo).most_common(17))
 print(ledger[min(both)])
