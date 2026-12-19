"""Reconstruct accepted requests from local proof material, then independently repeat each positive and each deletion control."""
from common import *
from prove_origins import invoke
from verify_alloc import prove,checked
from image import Image
from concurrent.futures import ProcessPoolExecutor
import csv
source=rd(z/'merge.json');wid=source['tested_worker'];run=z/source['verified_folder'];key=wid[:16]
folders=[('allocation','allocation-search'),('wide','wide-allocation'),('formatter','formatter-search'),('match','match-search'),('revisit','revisit-search'),('sibling-match','sibling-match-search'),('recontrol','recontrol-search'),('nested','nested-search'),('nested-match','nested-match-search')]
checks=z/'final-rechecks';root=z/'final'
def collect():
 proposals=defaultdict(list)
 for stage,file in [('literal',z/'literal-rechecks'/key/'replay.json'),('projection',z/'rechecks'/key/'replay.json'),('guided',z/'guided-native/replay.json'),('trace-follow',z/'trace-follow-native/replay.json')]:
  r=rd(file);assert r['worker_sha256']==wid
  for raw in r['checks']:
   if not raw['accepted']:continue
   n=raw['sample'];s=raw['slot'];detail=z/raw['proof']
   assert detail.stem==n and fh(detail)==raw['proof_hash']
   c=next(item for item in rd(detail)['hits'] if item['site']==s)
   assert c['mode'] in ('static','projection') and c['target']==raw['numeric']
   proposals[n].append((stage,detail,file,c,raw['results']))
 for group,dir0 in folders:
  checks0=z/(group+'-checks')
  assert {f.stem for f in checks0.glob('*.json')}=={n for n,s in left}
  for f in sorted(checks0.glob('*.json')):
   obj=rd(f);n=f.stem
   assert obj['sample']==n and obj['worker_sha256']==wid and obj['checker_sha256']==sha(checked.encode()) and obj['source_sha256']==fh(z/dir0/f.name)
   for item in obj['hits']:
    c=item['candidate'];assert 'trace' not in c and c['path'][-1]==c['site']
    proposals[n].append((group,f,f,dict(c,mode='static'),[item['full'],item['control']]))
 return proposals
def flag(cmd,prefix,default=''):
 matches=[s[len(prefix):] for s in cmd if s.startswith(prefix)]
 assert len(matches)<=1
 return matches[0] if matches else default
def repeat(n,c,r):
 # Execute only the pinned local worker via the canonical typed adapter, not a recorded shell command.
 cmd=r['command'];label=r['label']
 assert cmd[0]==str(worker) and '--kind=callx-route' in cmd and not any(k.startswith('--assume-') for k in cmd)
 path=list(map(int,flag(cmd,'--path-slots=').split(',')))
 assert path[-1]==c['site']
 if label=='full':assert path==c['path']
 exe=assets[n]
 regs=[];cells=[]
 req=dict(c,path=path,trace='')
 if c['mode']=='projection':
  req.update(trace=c['trace'])
  if c['elf_sha256']!=manifest[n]['sha256']:exe=z/'bank-programs'/(n+'.so')
  regs=[int(k) for k in flag(cmd,'--origin-register=').split(',') if k]
  addresses=[int(k) for k in flag(cmd,'--origin-words=').split(',') if k]
  cells=[(a,b) for a,b in c['prior_cells'] if a in addresses]
  assert [a for a,b in cells]==addresses
  assert set(regs)<=set(c['registers']) and fh(exe)==c['elf_sha256']
  if label=='full':assert regs==c['registers'] and list(map(list,cells))==c['prior_cells']
 assert str(exe)==cmd[1]
 got=invoke(n,req,regs,cells,exe,label,checks)
 assert got==r,(n,c['site'],label,got.get('exit'),got.get('error'),r.get('error'),got.get('sha256'),r.get('sha256'))
 return dict(label=label,status=r['exit'],digest=r.get('sha256'),error=r.get('error'),target=r.get('target'))
def sample(args):
 n,rows=args
 file=checks/(n+'.json')
 sig=sha(json.dumps([(g,fh(a),fh(b),c['site'],c['target']) for g,a,b,c,records0 in rows]).encode())
 if file.exists():
  prev0=rd(file);assert prev0['worker']==wid and prev0['signature']==sig and prev0['completed']==len(rows)
  return
 assert fh(assets[n])==manifest[n]['sha256']
 im=Image(n);facts=[]
 for stage,detail,original,c,requests in rows:
  s=c['site'];t=c['target'];assert (n,s) in left and requests and len(requests)>1
  data=(z/c['trace']).read_bytes() if c.get('trace') else None
  if c['mode']=='projection':assert data and sha(data)==c['trace_sha256'] and c['path'][1]!=c['recorded_successor']
  else:assert data is None
  proof=prove(im,c,data)
  assert proof and im.slot(proof['expression_result'])==t,(n,s,stage)
  assert requests[0]['label']=='full' and requests[0]['target']==t and requests[0]['exit']==0
  assert all(r.get('target')!=t and (r['exit']==0 or (r['exit']==1 and (r.get('error') or '').startswith('unproven call edge at slot '))) for r in requests[1:])
  result=[repeat(n,c,r) for r in requests]
  facts.append(dict(slot=s,mode=c['mode'],target=t,stage=stage,source=str(detail.relative_to(z)),source_hash=fh(detail),verification=str(original.relative_to(z)),verification_hash=fh(original),path_hash=sha(json.dumps(c['path']).encode()),heap_accesses=len(proof['heap_operations']),normal_returns=len(proof['normal_returns']),matched_calls=len(proof['guest_edges']),steps=len(c['path']),results=result))
 save(file,dict(sample=n,worker=wid,manifest=manifest[n]['sha256'],signature=sig,completed=len(rows),items=facts))
 print(n,len(rows),sum(len(v['results']) for v in facts),flush=True)
if __name__=='__main__':
 assert fh(worker)==wid
 checks.mkdir(exist_ok=True);proposal=collect()
 print('total',sum(map(len,proposal.values())),sum(len(x[-1]) for g in proposal.values() for x in g),flush=True)
 with ProcessPoolExecutor(2) as pool:list(pool.map(sample,sorted(proposal.items(),key=lambda p:-len(p[1]))))
 assert {f.stem for f in checks.glob('*.json')}==set(proposal) and fh(worker)==wid
 print('all verified',flush=True)
