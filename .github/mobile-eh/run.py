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
for opt in ("-O0","-O2"):
 flags='clang --target='+machine+' '+opt+' -c -fno-strict-aliasing -ffunction-sections -fdata-sections -Wno-deprecated-non-prototype '
 build([flags+'-std=c11 neverd_eh_msvc.c -o support.obj',flags+'neverd_eh_msvc_aarch64.S -o stubs.obj'])
 for image in ('clang','msvc'):
  for view in ('high','llvm'):
   key=image+'-'+view
   extra=(' /DCLANG_IMAGE' if image=='clang' else '')+(' /DLLVM_C' if view=='llvm' else '')
   build([flags+'-std=c11 '+key+'.c -o out.obj','cl /nologo /EHsc /MD /O2'+extra+' /Fecompare.exe compare.cpp out.obj support.obj stubs.obj vcruntime.lib /link /OPT:REF /INCREMENTAL:NO'])
   check(key+' '+opt,'compare.exe','C++ EH probe passed\n128 results and cleanups match\n')
if not all(r['match'] for r in rows):sys.exit(1)
