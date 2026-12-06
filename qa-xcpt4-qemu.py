from pathlib import Path
import ctypes,hashlib,json,os,shutil,subprocess,sys
h=Path.cwd(); dest=h/'armhf-process-images';dest.mkdir(exist_ok=True); fix=h/'unittests/Inputs/source-patch/additional-processes';s=h/'build-windows-eh/bin';lib=s/'libneverd.so';gcc=Path(shutil.which('arm-linux-gnueabihf-gcc'));clang=Path(shutil.which('clang'));cli=s/'neverd';qemu=Path(shutil.which('qemu-arm'));sysroot=Path('/usr/arm-linux-gnueabihf');loader=sysroot/'lib/ld-linux-armhf.so.3';sys.path[:0]=[str(h),str(h/'pluginsdk/python')]
from scripts import check_source_patch_additional_runtime as rt;from scripts import check_source_patch_pe_runtime as pe;from neverd_plugin.ffi import HostAPI
host=HostAPI(ctypes.CDLL(str(lib)));expected=rt.cases('linux','arm32');cases={};info={'commit':subprocess.check_output(['git','rev-parse','HEAD'],cwd=h,text=True).strip(),'library_sha256':pe.digest(lib),'runner':rt.runtime_identity('linux','arm32',qemu),'loader':str(loader),'toolchains':{str(v):subprocess.check_output([v,'--version'],text=True).splitlines()[0] for v in (clang,gcc)},'cases':cases}
for mode in ('arm','thumb'):
 original=fix/'originals'/('linux-arm32-'+mode+'.elf');original_hash=pe.digest(original);session=host.function('neverd_session_create')();assert session;symbols={}
 try:
  assert host.function('neverd_session_load')(session,os.fsencode(original))==1
  for i in range(host.function('neverd_func_count')(session)):
   name=host.owned_string('neverd_func_name',session,i).removeprefix('_')
   if name in ('original_helper','original_fp','target'):
    assert name not in symbols;symbols[name]=host.function('neverd_func_entry')(session,i)
 finally:host.function('neverd_session_destroy')(session)
 assert len(symbols)==3,symbols
 for label,wanted in expected.items():
  if not label.startswith(mode+'-'):continue
  profile=label.removeprefix(mode+'-');row={'expected':wanted[0][1],'observations':[]};cases[label]=row
  try:
   image=dest/(label+'.elf')
   if profile=='original':shutil.copyfile(original,image)
   else:
    case=next(k for k in pe.CASES if profile.startswith(k+'-'));route=profile.removeprefix(case+'-');binding='original_fp' if case=='floating-stack' else 'original_helper';args=[cli,'patch',original,'--entry=replacement',f"--func={symbols['target']:#x}",'--patch-report','-o',image,f'--bind=function:{binding}={symbols[binding]:#x}'];source=fix/(case+'.c');kind=route
    if route in ('supplied-object','gcc-object'):
     source=fix/'producers'/('linux-arm32-'+mode)/(case+'-'+route+'.o');args+=['--from-object='+str(source)]
    else:
     args+=['--from-source='+str(source),'--artifact='+('object' if route=='gcc-source' else route),'--language=c','--compiler-path='+str(gcc if route=='gcc-source' else clang)];
     if route=='gcc-source':args.append('--compiler=gcc')
    cp=subprocess.run(args,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,timeout=60);(dest/(label+'.patch.log')).write_text(cp.stdout);assert not cp.returncode,cp.stdout[-500:];reports=[r for l in cp.stdout.splitlines() if l.startswith('{') and (r:=json.loads(l)).get('schema')=='neverd.source-patch.v1'];assert len(reports)==1 and reports[0].get('success') and len(reports[0].get('installed',[]))==1
    if route in ('supplied-object','gcc-object'):assert reports[0].get('object_sha256')==pe.digest(source)
    row.update(input_sha256=pe.digest(source),route=route)
   assert pe.digest(original)==original_hash;assert rt.machine(image,'linux')==rt.PROFILES['linux','arm32'];image.chmod(0o755);row['image_sha256']=pe.digest(image)
   for arg,ret in wanted:
    for repeat in range(3):
     cmd=[qemu,'-L',sysroot,loader,image]+([str(arg)] if arg is not None else []);cp=subprocess.run(cmd,capture_output=True,text=True,timeout=20);row['observations'].append(cp.returncode);assert cp.returncode==ret,(cp.returncode,ret,cp.stderr[:120])
   row['passed']=True
  except Exception as exc:row['passed']=False;row['error']=str(exc);print('failed',label,row['error'][:330],flush=True)
  (dest/'results.json').write_text(json.dumps(info,indent=2))
print('passes',sum(x['passed'] for x in cases.values()),'of',len(cases),'observations',sum(len(x['observations']) for x in cases.values()),flush=True)

assert set(cases) == set(expected) and all(v["passed"] and len(v["observations"]) == 3 * len(expected[k]) for k, v in cases.items())
