"""Verify projected and literal paths on this build, including every original removal."""
from basis import *
import common,certify_all as cert,prove_origins as po
from verify_alloc import prove,checked
from concurrent.futures import ProcessPoolExecutor
from verifier import observe
groups=['fork','detour','second','older','construct','balanced','carried']
def collect():
 rows=defaultdict(list)
 for stage in groups+['rejoin','resume','motif','suffix','motifreturn','motiffollow']:
  folder=W/(stage+'-checks')
  assert {p.stem for p in folder.glob('*.json')}==set(programs)
  for n in programs:
   file=folder/(n+'.json');r=rd(file)
   assert r['sample']==n and r['source_sha256']==fh(W/(stage+'-search')/file.name)
   assert r['worker_sha256']==summary['worker_sha256'] and r['checker_sha256']==sha(checked.encode())
   for x in r['hits']:
    c=x['candidate'];assert (n,c['site']) in pending and not c.get('trace')
    rows[n].append((stage,file,file,dict(c,mode='static'),[x['full'],x['control']]))
 tested=W/'project-tested/replay.json'
 assert rd(tested)['worker']==summary['worker_sha256']
 for raw in rd(tested)['rows']:
  if not raw['accepted']:continue
  n=raw['sample'];s=raw['slot'];file=W/raw['proof']
  assert file.stem==n and fh(file)==raw['proof_hash'] and (n,s) in pending
  c=next(t for t in rd(file)['hits'] if t['site']==s)
  assert c['mode']=='projection' and c['target']==raw['numeric']
  rows[n].append(('scalars',file,tested,c,raw['results']))
 return rows
def verify_program(arg):
 n,proposals,root,wid=arg
 cert.wid=wid;cert.z=po.z=W;cert.checks=root;cert.Image=Image
 assert fh(assets[n])==manifest[n]['sha256']
 for stage,detail,original,c,reqs in proposals:
  if c['mode']=='projection':
   data=(W/c['trace']).read_bytes()
   assert sha(data)==c['trace_sha256'] and c['prior_cells']==[[x['address'],x['value']] for x in c['proof']]
   im=Image(n)
   assert all(observe(im,data,c['step'],x['address'])==x for x in c['proof'])
   assert c['path'][1]==c['alternate']!=c['recorded_successor']==struct.unpack_from('<Q',data,96*(c['step']+1)+88)[0]
  for req in reqs:
   cmd=req['command'];assert Path(cmd[0]) in [worker,W/'previous-worker']
   cmd[0]=str(worker)
 cert.sample((n,proposals))
 return n,fh(root/(n+'.json'))
def repeat(label):
 wid=fh(worker);root=W/label;root.mkdir(exist_ok=True)
 proposals=collect()
 assert not any(root.glob('*.json'))
 with ProcessPoolExecutor(2) as pool:
  hashes=dict(pool.map(verify_program,[(n,rs,root,wid) for n,rs in sorted(proposals.items())]))
 assert fh(worker)==wid
 rec=[(n,r) for n in sorted(hashes) for r in rd(root/(n+'.json'))['items']]
 sites={(n,r['slot']) for n,r in rec}
 assert sites<=pending
 stats=dict(worker=wid,previous=fh(ledger_path),hashes=hashes,proofs=len(rec),sites=len(sites),still_open=len(pending-sites),programs=len(hashes),controls=sum(len(r['results'])-1 for n,r in rec),stages=Counter(r['stage'] for n,r in rec),normal=sum(bool(r['normal_returns']) for n,r in rec))
 print({k:v for k,v in stats.items() if k!='hashes'})
 save(root/'index.json',stats)
if __name__=='__main__':repeat(sys.argv[1])
