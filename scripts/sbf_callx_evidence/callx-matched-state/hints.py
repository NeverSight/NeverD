from basis import *
import tarfile
def extract(f,idx,prefs):
 o=rd(f/(idx+'.index.json'));archive=f/o['archive'];assert fh(archive)==o['archive_sha256']
 selected={k:v for k,v in o['files'].items() if k.split('/')[0] in prefs and k.endswith('.json') and len(k.split('/'))==2}
 lookup=defaultdict(list)
 for k,v in selected.items():lookup[v['sha256']].append(k)
 with tarfile.open(archive,'r|gz') as fp:
  for m in fp:
   if m.name not in lookup:continue
   assert m.isfile()
   raw=fp.extractfile(m).read()
   for nm in lookup.pop(m.name):
    assert sha(raw)==selected[nm]['sha256']
    yield nm,json.loads(raw)
 assert not lookup,list(lookup)[:2]
old=W.parent/'callx-field-origins';recent=W.parent/'callx-object-paths'
if __name__=='__main__':
 for folder,key,prefs in [(old,'analysis',('screened','verified','library-walks','root-walks','object-walks')),(recent,'analysis',('callbacks','locals','factories','stronger','nested'))]:
  seen=set()
  for name,obj in extract(folder,key,prefs):
   what=name.split('/')[0]
   if what not in seen and len(str(obj))>220:print(what,list(obj)[:10] if isinstance(obj,dict) else None,str(obj)[:235]);seen.add(what)
