import sys,pathlib
E=pathlib.Path(__file__).resolve().parent
sys.path.insert(0,str(E.parent/'callx-initializer-flow'))
from initflow import *
prior=rd(D/'final-verification.json')
assert fh(D/'final/confirmed.jsonl')==prior['ledger_sha256']=='a0bb716ca1449b8678cb586ff4208875f1cec6605e366432e5a42c9d3feab645'
assert fh(D/'final/remaining.csv')==prior['open']
allrows={(r['sample'],r['slot']):r for r in lines(D/'final/confirmed.jsonl')}
todo={k for k,r in allrows.items() if r['disposition']=='no_target_or_unreachable_evidence'}
remaining=list(csv.DictReader(open(D/'final/remaining-origins.csv')))
assert len(allrows)==7574 and len(todo)==3096 and {(r['sample'],int(r['slot'])) for r in remaining}==todo
both=both&todo
names=sorted({k[0] for k in todo})
if __name__=='__main__':
    assert fh(worker)==prior['worker_sha256'] and git('rev-parse','HEAD')==prior['commit']
    assert len(manifest)==72 and all(fh(assets[n])==r['sha256'] for n,r in manifest.items())
    print(len(todo),len(names),len(both),fh(worker))
    for attr in ['origin_stop','field_byte','dereference_offsets','reg','required']:
        print(attr,Counter(r[attr] for r in remaining).most_common(16))
    save(E/'base.json',dict(base=prior,remaining=len(todo),intersect=len(both),count=len(names),manifest=len(manifest)))
    inputs.z=E;inputs.images()
class Image(image.Image):
    __init__=types.FunctionType(image.Image.__init__.__code__,dict(vars(image),z=E))
