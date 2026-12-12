from pathlib import Path
import os,subprocess,sys,shlex
platform=sys.argv[1]
root=Path(os.environ["RUNNER_TEMP"])/"mobile-eh"; root.mkdir(exist_ok=True)
go=Path("unittests/lift/eh/GoSourceEHTests.cpp").read_text()
cc=Path("unittests/lift/eh/ItaniumSourceEHTests.cpp").read_text()
def extract(text,name,language):
 return text.split(name+' = R"'+language+'(',1)[1].split(')'+language+'"',1)[0]
def run(args,**kwargs):
 print(shlex.join(map(str,args)),flush=True)
 subprocess.run(args,check=True,**kwargs)
if platform=='android':
 targets=[('amd64','x86_64-linux-android'),('arm64','aarch64-linux-android')]
else:
 targets=[('arm64','iphoneos'),('arm64','iphonesimulator')]
for arch,target in targets:
 out=root/target;out.mkdir()
 if platform=='android':
  ndk=Path(os.environ.get('ANDROID_NDK_LATEST_HOME') or os.environ['ANDROID_NDK_HOME'])
  tool=ndk/'toolchains/llvm/prebuilt/linux-x86_64/bin'
  clang=str(tool/(target+'29-clang'));clangxx=clang+'++'
 else:
  sdk=subprocess.check_output(['xcrun','--sdk',target,'--show-sdk-path'],text=True).strip()
  triple='arm64-apple-ios16.0'+('-simulator' if target=='iphonesimulator' else '')
  for prog in ['clang','clang++']:
   w=out/prog;w.write_text('#!/bin/sh\nexec xcrun --sdk '+target+' '+prog+' -target '+triple+' -isysroot '+shlex.quote(sdk)+' "$@"\n');w.chmod(0o755)
  clang=str(out/'clang');clangxx=str(out/'clang++')
 env={**os.environ,'GOOS':platform,'GOARCH':arch,'CGO_ENABLED':'1','CC':clang,'GOTOOLCHAIN':'local'}

 src=extract(go,'constexpr const char *DeferFixture','go')
 source=out/'defer.go';source.write_text(src)
 run(['go','version'])
 run([clang,'--version'])
 assert subprocess.check_output(['go','env','GOVERSION'],text=True,env=env).strip()=='go1.26.5'
 for name,flags in [('optimized',[]),('registered',['-gcflags=all=-N -l'])]:
  binary=out/(name+'.go.bin')
  run(['go','build','-trimpath',*flags,'-o',str(binary),str(source)],env=env)
  run(['go','version','-m',str(binary)])
  run(['file',str(binary)])
  import hashlib
  print(name,hashlib.sha256(src.encode()).hexdigest(),hashlib.sha256(binary.read_bytes()).hexdigest())
