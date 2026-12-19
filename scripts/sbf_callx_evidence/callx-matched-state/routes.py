"""Restore only paths from receipts; never use a certified edge as an input value."""
from basis import *
def references(n):
 records={};paths=set()
 for row in authority['new']:
  if row['sample']!=n:continue
  for p in row['proofs']:
   if p['mode']!='static':continue
   f=Z/p['proof']
   if f not in records:
    assert fh(f)==p['proof_sha256']
    records[f]=[x.get('candidate',x) for x in rd(f)['hits']]
   r=next(x for x in records[f] if x['site']==row['slot'] and x['target']==p['target'])
   assert int(r['path'][-1])==row['slot']
   paths.add(tuple(r['path']))
 return sorted(paths,key=lambda t:(len(t),t))
if __name__=='__main__':
 paths=[(n,path) for n in manifest for path in references(n)]
 print(len(paths),len({(n,p[-1]) for n,p in paths}),max(len(p) for n,p in paths))
 print(Counter(len(p)//100 for n,p in paths))
 print(Counter(n for n,p in paths).most_common(12))
