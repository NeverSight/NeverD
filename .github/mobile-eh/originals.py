import hashlib,os,platform,json,subprocess
from pathlib import Path
root=Path(os.environ['RUNNER_TEMP'])/'rust';root.mkdir()
src=Path(__file__).resolve().parent/'fixture.rs'
def sha(file):return hashlib.sha256(file.read_bytes()).hexdigest()
def observe(exe,args):
 r=subprocess.run([exe,*args],timeout=30,capture_output=True)
 return dict(status=r.returncode,stdout=r.stdout.decode(errors='replace').replace('\r\n','\n'),stderr=r.stderr.decode(errors='replace').replace('\r\n','\n'))
target='aarch64-pc-windows-msvc';rust=['rustc','+1.93.1','--target',target,'-C','debuginfo=2','-C','overflow-checks=no']
assert platform.machine().lower() in ('arm64','aarch64')
receipt=dict(host=platform.platform(),rustc=subprocess.check_output(['rustc','+1.93.1','-vV'],text=True),source_sha=sha(src),cases={})
for mode in ['abort','unwind']:
 for opt in ['0','2']:
  name=mode+opt
  exe=root/(name+'.exe')
  subprocess.run([*rust,'-C','opt-level='+opt,'-C','panic='+mode,src,'-o',exe],check=True)
  runs=[observe(exe,args) for args in [[],['panic']]]
  print(name,runs,flush=True)
  assert runs[0]['status']==0 and runs[0]['stdout']=='drop 5\nreturn 12\n'
  assert runs[1]['stdout']==('hook\n' if mode=='abort' else 'hook\ndrop -19\ncaught -19\n')
  assert (runs[1]['status']!=0)==(mode=='abort')
  receipt['cases'][name]=dict(sha256=sha(exe),runs=runs)
(root/'receipt.json').write_text(json.dumps(receipt,indent=2))
