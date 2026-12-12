import hashlib,json,os,shutil,subprocess,sys
from pathlib import Path
from tools import setup, output
p=Path(__file__).resolve().parent
targets=['aarch64-apple-ios','aarch64-apple-ios-sim'] if sys.argv[1]=='apple' else ['aarch64-linux-android','x86_64-linux-android']
dst=Path(os.environ['RUNNER_TEMP'])/'originals'
source=p/'fixture.rs'
for target in targets:
 rust,cc,cxx,env,version=setup(target)
 for mode in ['abort','unwind']:
  d=dst/target/mode; d.mkdir(parents=True)
  exe=d/'original'
  subprocess.run(rust+['-C','panic='+mode,str(source),'-o',str(exe)],env=env,check=True)
  if '-apple' in target:
   subprocess.run(['dsymutil',str(exe)],check=True)
   format=output(['xcrun','vtool','-show-build',str(exe)])
  else:
   format=output([str(Path(cc[0]).parent/'llvm-readelf'),'-h','-lW',str(exe)])
  (d/'receipt.json').write_text(json.dumps({'target':target,'panic':mode,'source_sha256':hashlib.sha256(source.read_bytes()).hexdigest(),'original_sha256':hashlib.sha256(exe.read_bytes()).hexdigest(),'format':format,**version},indent=2))
  print(target,mode,exe.stat().st_size,format[:500],flush=True)
