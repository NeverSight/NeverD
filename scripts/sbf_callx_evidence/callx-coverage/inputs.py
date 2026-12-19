from common import *
def selfarch(group,select,root=p):
 ix=rd(root/(group+'.index.json'));arc=root/ix['archive'];assert fh(arc)==ix['archive_sha256']
 rels=defaultdict(list)
 for name,rec in ix['files'].items():
  if select(name):rels[rec['sha256']].append(name)
 seen=set()
 with tarfile.open(arc,'r|gz') as t:
  for member in t:
   if member.name not in rels:continue
   b=t.extractfile(member).read();assert sha(b)==member.name
   for rel in rels[member.name]:dest=z/rel;dest.parent.mkdir(parents=True,exist_ok=True);dest.write_bytes(b)
   seen.add(member.name)
 assert seen==rels.keys()
 print(group,sum(map(len,rels.values())),flush=True)
def restore_historical():
 historical={r['file'] for r in rd(p/'traces-previous-worker.json')};wanted={str(Path(f).with_suffix(ext)) for f in historical for ext in ('.regs','.insns','.exec.sha256','.program_id')}
 for group,root,prefix in [('bank-captures',h,'inputs/'),('recorded-traces',d,'inputs/earlier/'),('supplement',d,'inputs/earlier/')]:
  ix=rd(root/(group+'.index.json'));arc=root/ix['archive'];assert fh(arc)==ix['archive_sha256']
  with tarfile.open(arc,'r|gz') as t:
   for it in t:
    rel=prefix+it.name
    if rel not in wanted:continue
    b=t.extractfile(it).read();assert sha(b)==ix['files'][it.name]['sha256'];f=z/rel;f.parent.mkdir(parents=True,exist_ok=True);f.write_bytes(b);wanted.remove(rel)
 assert not wanted
def images():
 root=a/'normal-call-bindings';ix=rd(root/'canonical-captures.index.json');arc=root/'canonical-captures.tar.gz';assert fh(arc)==ix['archive_sha256']
 seen=set();(z/'images').mkdir(exist_ok=True)
 with tarfile.open(arc,'r|gz') as t:
  for it in t:
   n=Path(it.name).name
   if it.isfile() and n in manifest:
    b=t.extractfile(it).read();assert sha(b)==ix['verified_decompressed_members'][it.name]['sha256']==canon[n]['capture'] and fh(cache/manifest[n]['file'])==canon[n]['sha256'];(z/'images'/n).write_bytes(b);seen.add(n)
 assert seen==set(manifest)

if __name__=='__main__':
 images()
 print('72 canonical captures and ELF inputs verified')
