import os,subprocess,platform
from pathlib import Path
out=Path(os.environ['RUNNER_TEMP'])/'arm-eh';out.mkdir()
source=Path('unittests/lift/eh/MsvcSourceEHTests.cpp').read_text()
for tag,name,ext in [('ScalarFixture','scalar','cpp'),('RustFixture','unwind','rust')]:
 txt=source.split(tag+' = R"'+ext+'(',1)[1].split(')'+ext+'"',1)[0]
 path=out/(name+('.rs' if ext=='rust' else '.cpp'));path.write_text(txt)
 if ext=='cpp':
  vs=Path(os.environ['ProgramFiles(x86)'])/'Microsoft Visual Studio/Installer/vswhere.exe'
  root=subprocess.check_output([str(vs),'-latest','-products','*','-property','installationPath'],text=True).strip()
  cmd=out/'build.cmd'
  cmd.write_text('@echo off\ncall "'+root+'\\Common7\\Tools\\VsDevCmd.bat" -arch=arm64\nif errorlevel 1 exit /b %errorlevel%\ncl /nologo /EHs /DmainCRTStartup=neverd_wine_entry /MD /Od /Zi /Fescalar.exe scalar.cpp legacy_stdio_definitions.lib msvcprt.lib ucrt.lib vcruntime.lib /link /DEBUG /INCREMENTAL:NO\n')
  subprocess.run(['cmd','/c',str(cmd)],cwd=out,check=True)
 else:
  subprocess.run(['rustup','toolchain','install','1.93.1','--profile','minimal','-t','aarch64-pc-windows-msvc'],check=True)
  subprocess.run(['rustc','+1.93.1','--target','aarch64-pc-windows-msvc','-C','panic=unwind','-C','debuginfo=2','-C','opt-level=2',str(path),'-o',str(out/(name+'.exe'))],cwd=out,check=True)
 p=subprocess.run([str(out/(name+'.exe'))],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=25);print(platform.machine(),name,p.returncode,p.stdout,flush=True);p.check_returncode();(out/(name+'.trace')).write_bytes(p.stdout)
