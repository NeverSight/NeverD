from pathlib import Path
import json,os,hashlib,sys,subprocess,shutil,re,traceback
from tools import setup
target=sys.argv[1];p=Path(__file__).resolve().parent;rs=p/'fixture.rs'
d=Path(os.environ['RUNNER_TEMP'])/target;d.mkdir(exist_ok=True)
apple='apple' in target; android=not apple; run='sim' in target or 'x86_64' in target
rust,cc,cxx,env,version=setup(target)
def sha(path): return hashlib.sha256(path.read_bytes()).hexdigest()
def build(args):subprocess.run(list(map(str,args)),env=env,check=True)
def check(binary,args):
 if apple:
  build(['codesign','--force','--sign','-',binary]);cmd=['xcrun','simctl','spawn',os.environ['SIMULATOR_UDID'],str(binary),*args]
 else:
  remote='/data/local/tmp/rs2995/'+binary.name
  build(['adb','push',binary,remote]);build(['adb','shell','chmod','755',remote])
  cmd=['adb','shell','LD_LIBRARY_PATH=/data/local/tmp/rs2995',remote,*args]
 pp=subprocess.run(cmd,capture_output=True,timeout=50,env=env)
 return dict(status=pp.returncode,stdout=pp.stdout.decode(errors='replace').replace('\r\n','\n'),stderr=pp.stderr.decode(errors='replace').replace('\r\n','\n'))
if android and run:
 build(['adb','shell','mkdir','-p','/data/local/tmp/rs2995'])
 build(['adb','push',Path(cc[0]).parent.parent/'sysroot/usr/lib'/target/'libc++_shared.so','/data/local/tmp/rs2995/'])
rows=[]
for mode in ['abort','unwind']:
 original=Path('originals')/target/mode/'original';original.chmod(0o755)
 manifest=json.loads(original.with_name('receipt.json').read_text())
 assert sha(original)==manifest['original_sha256'] and sha(rs)==manifest['source_sha256']
 assert manifest['sdk']==version['sdk'] and manifest['rustc']==version['rustc']
 for view in ['high','llvm']:
  inputs=p/target/mode/view
  b=d/(mode+'-'+view);b.mkdir()
  source=inputs/'unit.c';translated=b/'translated'
  row=dict(mode=mode,view=view,original=manifest['original_sha256'],c=sha(source),links=False,runs=[]);rows.append(row)
  try:
   obj=b/'unit.o'
   build(cc+['-std=c11','-O2','-funwind-tables','-fno-strict-aliasing','-c',source,'-o',obj])
   link=rust+['-C','panic='+mode,'--cfg','translated',rs,'-o',translated,'-C','link-arg='+str(obj)]
   for extra in [*inputs.glob('*.cpp'),*inputs.glob('*.S')]:
    single=b/(extra.name+'.o')
    build(cxx+['-std=c++17','-O2','-c',extra,'-o',single])
    link+=['-C','link-arg='+str(single)]
   if mode=='unwind':link+=['-C','link-arg='+('-lc++' if apple else '-lc++_shared')]
   build(link);row['links']=True;row['translated']=sha(translated)
   if run:
    for args in [[],['panic']]:
     a=check(original,args);z=check(translated,args)
     isabort=bool(args and mode=='abort')
     expected=('hook\n' if isabort else 'hook\ndrop -19\ncaught -19\n') if args else 'drop 5\nreturn 12\n'
     ok=(a['status']==z['status'] and (a['status']!=0 if isabort else a['status']==0) and a['stdout']==z['stdout'] and a['stdout'].startswith(expected))
     row['runs'].append(dict(args=args,original=a,translated=z,matched=ok))
  except Exception as exc:
   traceback.print_exc();row['error']=repr(exc)
  print(row,flush=True)
  (d/'receipt.json').write_text(json.dumps(dict(target=target,version=version,cases=rows),indent=2))
assert len(rows)==4 and all(r['links'] and 'error' not in r and len(r['runs'])==(2 if run else 0) and all(test['matched'] for test in r['runs']) for r in rows)
