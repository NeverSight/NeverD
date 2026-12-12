from pathlib import Path
import json,os,sys,subprocess,tarfile,shutil
from reachable import reachable
target=sys.argv[1]; d=Path(os.environ['RUNNER_TEMP'])/target;d.mkdir()
with tarfile.open(Path('.github/mobile-eh')/(target+'.tar.gz')) as t:t.extractall(d,filter='data')
ios=target.startswith('iphone')
def out(args,**kw):return subprocess.check_output(args,text=True,**kw).strip()
def call(args,**kw):subprocess.run(args,check=True,**kw)
if ios:
 sdk=out(['xcrun','--sdk',target,'--show-sdk-path'])
 triple='arm64-apple-ios16.0'+('-simulator' if 'simulator' in target else '')
 cc=['xcrun','--sdk',target,'clang','-target',triple,'-isysroot',sdk]
 cxx=cc.copy();cxx[3]='clang++'
 nm=str(d/'nm-darwin');Path(nm).write_text("""#!/usr/bin/env python3
import sys,subprocess
sys.exit(subprocess.call(['xcrun','nm','-gj',('-U' if '--defined-only' in sys.argv else '-u'),sys.argv[-1]]))
""");Path(nm).chmod(0o755)
else:
 ndk=Path(os.environ.get('ANDROID_NDK_LATEST_HOME') or os.environ['ANDROID_NDK_HOME'])
 tools=ndk/'toolchains/llvm/prebuilt/linux-x86_64'
 cc=[str(tools/'bin'/(target+'29-clang'))];cxx=[cc[0]+'++'];nm=str(tools/'bin/llvm-nm')
records=[]; device=os.environ.get('SIMULATOR_UDID','')
def execute(binary,args):
 if ios:
  call(['codesign','--force','--sign','-',str(binary)],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
  argv=['xcrun','simctl','spawn',device,str(binary),*args]
 else:
  remote='/data/local/tmp/eh2995/'+binary.parent.name+'-'+binary.name
  call(['adb','push',str(binary),remote],stdout=subprocess.DEVNULL)
  call(['adb','shell','chmod','755',remote])
  argv=['adb','shell','LD_LIBRARY_PATH=/data/local/tmp/eh2995',remote,*args]
 p=subprocess.run(argv,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=40)
 return p.returncode,(p.stdout+p.stderr).replace(b'\r\n',b'\n')
native=target in ('iphonesimulator','x86_64-linux-android')
if native and not ios:
 call(['adb','shell','mkdir','-p','/data/local/tmp/eh2995'])
 call(['adb','push',str(tools/'sysroot/usr/lib'/target/'libc++_shared.so'),'/data/local/tmp/eh2995/'])
for kind in ['pinned','defer','scalar']:
 case=d/kind
 for v in ['high','llvm']:
  p=case/v;log=d/(kind+'-'+v+'.log');result=dict(case=kind,view=v,linked=False,runs=[])
  try:
   with log.open('w') as f:
    save=os.dup(2);os.dup2(f.fileno(),2)
    try:
     exe=p/'translated'
     if kind!='scalar':
      obj=reachable(cc,nm,p,case/'driver.c',['-O2','-Wno-deprecated-non-prototype'])
      call(cc+['-O2','-I','support',*map(str,obj),'support/neverd_go.c','storage.c','storage.S','-o',str(exe)],cwd=p)
     else:
      call(cc+['-O2','-std=c11','-fno-strict-aliasing','-funwind-tables','-fexceptions','-I','support','-c','unit1.c','-o','unit.o'],cwd=p)
      extra=['unit.o']
      for name in ['storage.c','storage.S']:
       if (p/name).exists():
        call(cc+['-c',name,'-o',name+'.o'],cwd=p);extra.append(name+'.o')
      call(cxx+['-O2','-DNEVERD_TRANSLATED',str(case/'driver.cpp'),*extra,*map(str,(p/'support').glob('*.S')),*map(str,(p/'support').glob('*.cpp')),'-o',str(exe)],cwd=p)
    finally:os.dup2(save,2);os.close(save)
   result['linked']=True
   if native:
    (case/'original').chmod(0o755)
    for args in ([[]] if kind=='scalar' else [[],['crash']]):
     a,b=execute(case/'original',args),execute(exe,args)
     line=lambda buf:buf.splitlines()[0] if buf.splitlines() else b''
     ok=a[0]==b[0]==(2 if args else 0) and ((line(a[1])==line(b[1])) if args else (a[1]==b[1] and bool(a[1])))
     result['runs'].append(dict(args=args,matched=ok,original_status=a[0],translated_status=b[0],original_output=a[1].decode(errors='replace')[:2500],translated_output=b[1].decode(errors='replace')[:2500]))
  except Exception as e:
   result['error']=str(e);print(log.read_text(errors='replace')[-3500:])
  records.append(result);print(result,flush=True)
  (d/'observations.json').write_text(json.dumps(records,indent=2))
assert len(records)==6 and all(r['linked'] and ('error' not in r) and all(k['matched'] for k in r['runs']) for r in records)
