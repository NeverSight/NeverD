from pathlib import Path
import hashlib,json,os,platform,shutil,subprocess,sys,tarfile,shlex
target=sys.argv[1]
d=Path(os.environ['RUNNER_TEMP'])/target
d.mkdir(parents=True,exist_ok=True)
src=Path(__file__).resolve().parent/(target+'.tar.gz')
with tarfile.open(src) as t:t.extractall(d,filter='data')
def digest(f):return hashlib.sha256(f.read_bytes()).hexdigest()
def out(args):return subprocess.check_output(args,text=True).strip()
def run(args,**kw):subprocess.run(args,check=True,**kw)
receipt=json.loads((d/'receipt.json').read_text())
for f,h in receipt['inputs'].items():assert digest(d/f)==h,f
win=target.startswith('windows')
ios=target.startswith('iphone')
android='android' in target
apply=target not in ('aarch64-linux-android','iphoneos')
suffix='.exe' if win else ''
if ios:
 sdk=out(['xcrun','--sdk',target,'--show-sdk-path'])
 triple='arm64-apple-ios16.0'+('-simulator' if 'simulator' in target else '')
 cc=['xcrun','--sdk',target,'clang','-target',triple,'-isysroot',sdk]
 if apply:
  device=os.environ['SIMULATOR_UDID']
  runtime=next(k for k,ds in json.loads(out(['xcrun','simctl','list','devices','--json']))['devices'].items() if any(v['udid']==device for v in ds))
 else:runtime=out(['xcrun','--sdk',target,'--show-sdk-version'])
elif android:
 ndk=Path(os.environ.get('ANDROID_NDK_LATEST_HOME') or os.environ['ANDROID_NDK_HOME'])
 cc=[str(ndk/'toolchains/llvm/prebuilt/linux-x86_64/bin'/(target+'29-clang'))]
 if apply:
  run(['adb','shell','mkdir','-p','/data/local/tmp/eh2995'])
  runtime=out(['adb','shell','getprop','ro.build.version.sdk'])
 else:runtime=(ndk/'source.properties').read_text()
else:
 want='aarch64' if target.endswith('arm64') else 'x86_64'
 actual=platform.machine().lower().replace('amd64','x86_64').replace('arm64','aarch64')
 assert want==actual,(want,actual)
 cc=[os.environ.get('CC','clang')]
 if win:cc+=['--target='+want+'-pc-windows-msvc','-fms-extensions']
 runtime=platform.platform()
receipt.update(target=target,runtime=runtime,clang=out(cc+['--version']),executed=apply,profiles=[])
def execute(exe,args):
 if ios:
  exe.chmod(0o755)
  run(['codesign','--force','--sign','-',str(exe)],capture_output=True)
  cmd=['xcrun','simctl','spawn',device,str(exe),*args]
 elif android:
  name='/data/local/tmp/eh2995/'+exe.name
  run(['adb','push',str(exe),name],capture_output=True);run(['adb','shell','chmod','755',name])
  cmd=['adb','shell',name,*args]
 else:
  exe.chmod(0o755);cmd=[str(exe),*args]
 p=subprocess.run(cmd,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=60)
 b=p.stdout.replace(b'\r\n',b'\n')
 return [p.returncode,b.splitlines()[0].decode(errors='replace') if args and b else b.decode(errors='replace')]
for view in ('high','llvm'):
 for level in ('-O0','-O2'):
  p=d/view
  exe=p/(view+level+suffix)
  row=dict(view=view,level=level,checks=[])
  receipt['profiles'].append(row)
  try:
   cmd=cc+['-std=c11',level,'-w','-fno-strict-aliasing','-I','support','../driver.c',*sorted(f.name for f in p.glob('unit*.c')),'storage.c','storage.S','support/neverd_go.c']
   if not win:cmd+=['-pthread']
   if win:cmd+=['-fuse-ld=lld']
   z=subprocess.run(cmd+['-o',str(exe)],cwd=p,capture_output=True)
   assert z.returncode==0,z.stderr.decode(errors='replace')[-2200:]
   row['translated']=digest(exe)
   if apply:
    for args,expected in [([],[0,'7\n']),(['crash'],[2,'fatal error: terminal control'])]:
     a=execute(d/('original'+suffix),args);b=execute(exe,args)
     row['checks'].append(dict(args=args,original=a,translated=b,match=a==b==expected))
     assert a==b==expected,(a,b)
  except Exception as e:
   row['error']=str(e)
  print(row,flush=True)
  (d/'observations.json').write_text(json.dumps(receipt,indent=2)+'\n')
assert all('error' not in p and len(p['checks'])==(2 if apply else 0) for p in receipt['profiles'])
