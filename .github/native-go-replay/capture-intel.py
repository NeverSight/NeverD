from pathlib import Path
import hashlib,json,platform,subprocess,sys,tarfile
assert (platform.system(),platform.machine())==('Darwin','x86_64')
out=Path(sys.argv[2]);out.mkdir(parents=True,exist_ok=True);receipt={}
subprocess.run(['rustup','toolchain','install','1.93.1','--profile','minimal'],check=True)
with tarfile.open(sys.argv[1],'r:gz') as inp:
 for name,rows in json.load(inp.extractfile('manifest.json')).items():
  source,sha=next(iter(rows[0]['sources'].items()));data=inp.extractfile('blobs/'+sha).read();assert hashlib.sha256(data).hexdigest()==sha
  cpp=source.endswith('.cpp')
  for level in (['O0','O2'] if cpp else ['O2']):
   wd=out/(name+'-'+level);wd.mkdir();(wd/source).write_bytes(data)
   args=(['clang++','-g','-std=c++17','-'+level] if cpp else ['rustc','+1.93.1','-g','-C','opt-level=2'])
   if 'WithPanicAbort' in name:args += ['-C','panic=abort']
   args += [source,'-o','original']
   subprocess.run(args,cwd=wd,check=True)
   subprocess.run(['dsymutil','original','-o','original.dSYM'],cwd=wd,check=True)
   result={'build':args,'sha256':hashlib.sha256((wd/'original').read_bytes()).hexdigest(),'source_sha256':sha,'runs':[]}
   for a in dict.fromkeys(tuple(r['args']) for r in rows):
    x=subprocess.run([str(wd.resolve()/'original'),*a],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=40)
    result['runs'].append({'args':a,'status':x.returncode,'output':x.stdout.decode(errors='replace')})
   receipt[wd.name]=result
(out/'receipt.json').write_text(json.dumps(receipt,indent=2,sort_keys=True)+'\n')
