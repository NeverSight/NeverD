from pathlib import Path
import subprocess,hashlib,json,platform
assert (platform.system(),platform.machine())==('Darwin','x86_64')
out=Path('originals');out.mkdir();records={}
version=subprocess.check_output(['clang','--version'],text=True).splitlines()[0]
for test,spec in json.load(open('fixtures.json')).items():
 for level in ('O0','O2'):
  wd=out/(test+'-'+level);wd.mkdir()
  for name,src in spec['sources'].items():
   assert name in ('fixture.cpp','frame.c','main.cpp')
   (wd/name).write_text(src)
  cmds=[]
  if 'frame.c' in spec['sources']:
   cmds.append(['clang','-std=c11','-'+level,'-g','-fexceptions','-c','frame.c','-o','frame.o'])
   cmds.append(['clang++','-std=c++17','-'+level,'main.cpp','frame.o','-o','original'])
  else:cmds.append(['clang++','-std=c++17','-'+level,'-g']+(['-pthread'] if 'TwoThreads' in test else [])+['fixture.cpp','-o','original'])
  for c in cmds:subprocess.run(c,cwd=wd,check=True)
  result={'build':cmds,'sha256':hashlib.sha256((wd/'original').read_bytes()).hexdigest(),'sources':{k:hashlib.sha256(s.encode()).hexdigest() for k,s in spec['sources'].items()},'compiler':version,'runs':[]}
  for args,expected in spec['runs']:
   r=subprocess.run(['./original',*args],cwd=wd,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=25)
   assert r.returncode==expected,(test,level,r.returncode)
   result['runs'].append({'args':args,'status':r.returncode,'stdout':r.stdout.decode(),'stderr':r.stderr.decode()})
   print(test,level,args,r.returncode)
  records[wd.name]=result
(out/'receipt.json').write_text(json.dumps(records,indent=2,sort_keys=True))
assert len(records)==22
