from pathlib import Path
import hashlib,json,os,platform,subprocess,sys,tarfile,tempfile,re
assert (platform.system(),platform.machine())==('Linux','aarch64')
def sha(v):return hashlib.sha256(v).hexdigest()
bundle=Path('inputs.tar.gz');out=Path('evidence');out.mkdir(exist_ok=True)
with tarfile.open(bundle,'r:gz') as ar,tempfile.TemporaryDirectory() as tmp:
 data=json.load(ar.extractfile('manifest.json'));root=Path(tmp)
 data.update(kernel=platform.release(),machine=platform.machine(),glibc=platform.libc_ver(),bundle_sha256=sha(bundle.read_bytes()))
 for key,cases in data['cases'].items():
  for case in cases:
   pair=[]
   for role in ('original','translated'):
    h=case[role];assert re.fullmatch('[a-f0-9]{64}',h)
    prog=root/h
    if not prog.exists():
     blob=ar.extractfile('blobs/'+h).read()
     assert sha(blob)==h and blob[:4]==b'\x7fELF' and blob[18:20]==b'\xb7\0'
     prog.write_bytes(blob);prog.chmod(0o700)
    r=subprocess.run([str(prog),*case['args']],cwd=root,env={'PATH':'/usr/bin:/bin','LC_ALL':'C'},stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=40)
    case[role+'_run']=dict(exit=r.returncode,out=sha(r.stdout),err=sha(r.stderr))
    pair.append((r.returncode,r.stdout,r.stderr))
   case['match']=pair[0]==pair[1] and pair[0][0]==case['expected_status']
   print(key,case['route'],case['optimization'],case['args'],case['match'],flush=True)
   if not case['match']: print(str(pair)[:700])
   (out/'receipt.json').write_text(json.dumps(data,sort_keys=True,indent=2)+'\n')
 cases=[r for runs in data['cases'].values() for r in runs]
 assert len(cases)==62 and all(c['match'] for c in cases)
