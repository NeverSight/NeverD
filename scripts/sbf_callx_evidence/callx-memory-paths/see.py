from entry import *
import equality as eq
print(eq.va.__file__,eq.cert.__file__)
(E/'original-check.txt').write_text(eq.extended)
for f in sorted((D/'joint-proofs').glob('*.json')):
 for b in rd(f)['failed']:
    c=b['record']['candidate'];v=b['record']
    print(f.stem,b['site'],c['target'],len(c['path']),list(v.keys()), str({k:str(u)[:220] for k,u in v.items() if k not in ('candidate','proof')})[:240])
    if f.stem=='saber':print({k:str(u)[:92] for k,u in v.get('proof',{}).items()})
