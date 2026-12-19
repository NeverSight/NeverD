"""Restore a single verified copy of every unique offline input. Never unpack archive paths."""
from common import *
def traces():
 unique={}
 for r in records:
  n=r['sample'];dig=r['regs_sha256']
  assert Path(r['file']).stem==dig[:16]
  obj=dict(sample=n,trace=f'traces/{n}/{dig[:16]}.regs',trace_sha256=dig,steps=r['steps'],elf_sha256=r['elf_sha256'],program_id=manifest[n]['program_id'],files={'.regs':dig,'.insns':r['insns_sha256'],'.exec.sha256':sha(r['elf_sha256'].encode()),'.program_id':sha(manifest[n]['program_id'].encode())})
  assert unique.setdefault(dig,obj)==obj
 return unique
def restore():
 unique=traces()
 pending=defaultdict(set);members={}
 for tr in unique.values():
  for suf,digest in tr['files'].items():pending[digest].add((z/tr['trace']).with_suffix(suf))
  n=tr['sample'];spec=manifest[n];dg=tr['elf_sha256']
  if spec['sha256']!=dg and dg not in members:
   assert dg==spec['onchain_sha256'] and fh(assets[n])==spec['sha256']
   b=assets[n].read_bytes().ljust(spec['onchain_size'],b'\0')
   assert sha(b)==dg
   path=z/'bank-programs'/(n+'.so');path.parent.mkdir(exist_ok=True)
   if not path.exists():path.write_bytes(b)
   assert fh(path)==dg
   members[dg]=dict(frozen=spec['sha256'],zero_pad_to=len(b),sample=n)
 assert len(unique)==981
 stack=rd(prev/'restored-inputs.json')['archives']+[dict(path='new-captures.tar.gz',sha256=rd(prev/'new-captures.index.json')['archive_sha256'])]
 for archive in reversed(stack):
  ar=prev/archive['path'];info=rd(ar.with_name(ar.name.replace('.tar.gz','.index.json')))
  lookup={name:v['sha256'] for name,v in info.get('files',info.get('verified_decompressed_members',{})).items() if v['sha256'] in pending}
  if not lookup:continue
  assert fh(ar)==archive['sha256']
  print(ar.parent.name,ar.name,len(pending),len(lookup),flush=True)
  need=set(lookup.values())
  with tarfile.open(ar,'r|gz') as stream:
   for f in stream:
    dig=lookup.get(f.name,f.name)
    if dig not in need:continue
    buf=stream.extractfile(f).read()
    assert f.isfile() and len(buf)==f.size and sha(buf)==dig
    for dest in sorted(pending.pop(dig)):
     dest.parent.mkdir(exist_ok=True,parents=True)
     if not dest.exists():dest.write_bytes(buf)
     assert fh(dest)==dig
    members[dig]=dict(archive=str(ar.relative_to(prev)),member=f.name,size=f.size,archive_sha256=archive['sha256'])
    need.remove(dig)
    if not need:break
  assert not need
 if pending:print('missing',len(pending),str(next(iter(pending.values())))[:220])
 assert not pending
 for dig,tr in unique.items():assert (z/tr['trace']).stat().st_size==96*tr['steps']
 save(z/'sources.json',dict(traces=unique,members=members))
 print('verified',len(members),len(unique))
if __name__=='__main__':restore()
