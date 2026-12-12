from pathlib import Path
import sys,subprocess as sp,os,json,shutil
machine='aarch64-pc-windows-msvc'
vs=Path(os.environ['ProgramFiles(x86)'])/'Microsoft Visual Studio/Installer/vswhere.exe'
root=sp.check_output([str(vs),'-latest','-products','*','-property','installationPath'],text=True).strip()
base=Path(__file__).resolve().parent
out=Path(os.environ['RUNNER_TEMP'])/'check'
shutil.copytree(base,out)
rows=[]
def build(lines):
 cmd=out/'build.cmd'
 cmd.write_text('@echo off\ncall "'+root+'\\Common7\\Tools\\VsDevCmd.bat" -arch=arm64\nif errorlevel 1 exit /b 1\n'+'\nif errorlevel 1 exit /b 1\n'.join(lines)+'\n')
 sp.run([str(cmd)],check=True,cwd=out,timeout=150)
def check(label,name,want):
 r=sp.run([str(out/name)],cwd=out,capture_output=True,timeout=30)
 text=r.stdout.decode(errors='replace').replace('\r\n','\n')
 row=dict(index=label,status=hex(r.returncode&0xffffffff),out=text,error=r.stderr.decode(errors='replace')[:250],match=r.returncode==0 and text==want and not r.stderr)
 print(row,flush=True);rows.append(row)
 (out/'results.json').write_text(json.dumps(rows,indent=2))
 return text
sp.run(['rustup','toolchain','install','1.93.1','--profile','minimal','-t',machine],check=True)
cl='cl /nologo /EHs /DmainCRTStartup=neverd_wine_entry /MD /Od /Zi /Fescalar.exe scalar.cpp legacy_stdio_definitions.lib msvcprt.lib ucrt.lib vcruntime.lib '
rustc='rustc +1.93.1 --target '+machine+' -C panic=unwind -C debuginfo=2 -C opt-level=2 unwind.rs -o unwind.exe '
build([cl+'/link /DEBUG /INCREMENTAL:NO',rustc])
scalar=check('scalar original','scalar.exe','cleanup\nnormal = 0\ncleanup\ncaught 42\nexception = 42\n')
rust=check('rust original','unwind.exe','drop 0\ndrop 1\ndrop 2\nnormal = 7\nhook\ndrop 1\ndrop 2\npanic = -3\nhook\ndrop 1\nmain caught 5\n')
if not all(x['match'] for x in rows):sys.exit(1)
for opt in ['-O0','-O2']:
 steps=[]
 flags='clang --target='+machine+' '+opt+' -c -fno-strict-aliasing -ffunction-sections -fdata-sections -Wno-deprecated-non-prototype -Wno-incompatible-pointer-types-discards-qualifiers '
 for f in ['neverd_eh_msvc.c','neverd_eh_msvc_aarch64.S','neverd_abi_aarch64.S','image.c']:
  steps.append(flags+('-std=c11 ' if f.endswith('.c') else '')+f+' -o '+Path(f).stem+'.obj')
 build(steps)
 support='neverd_eh_msvc.obj neverd_eh_msvc_aarch64.obj'
 for view in ['high','llvm']:
  build([flags+'-std=c11 1'+view+'.c -o translated.obj',cl+'/DNEVERD_TRANSLATED translated.obj image.obj '+support+' /link /DEBUG /INCREMENTAL:NO'])
  check('scalar '+view+' '+opt,'scalar.exe',scalar)
  build([flags+'-std=c11 2'+view+'.c -o translated.obj',rustc+'--cfg translated -C link-arg=translated.obj '+' '.join('-C link-arg='+k for k in support.split())])
  check('rust inner '+view+' '+opt,'unwind.exe',rust)
  build([flags+'-std=c11 3'+view+'.c -o outer.obj',rustc+'--cfg translated --cfg full_translation -C link-arg=translated.obj -C link-arg=outer.obj -C link-arg=neverd_abi_aarch64.obj '+' '.join('-C link-arg='+k for k in support.split())])
  check('rust inner + outer '+view+' '+opt,'unwind.exe',rust)
if not all(x['match'] for x in rows):sys.exit(1)
