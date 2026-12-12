from pathlib import Path
import sys,subprocess as sp,os,json
arm=sys.argv[1]=='arm64'
arch='arm64' if arm else 'x64'
machine='aarch64' if arm else 'x86_64'
vs=Path(os.environ['ProgramFiles(x86)'])/'Microsoft Visual Studio/Installer/vswhere.exe'
root=sp.check_output([str(vs),'-latest','-products','*','-property','installationPath'],text=True).strip()
base=Path(__file__).resolve().parent
out=Path(os.environ['RUNNER_TEMP'])/'check';out.mkdir()
runner=out/'setup.cmd'
runner.write_text('@echo off\ncall "'+root+'\\Common7\\Tools\\VsDevCmd.bat" -arch='+arch+'\nif errorlevel 1 exit /b 1\n%*\n')
def run(args,wd=out): sp.run([str(runner),*map(str,args)],check=True,cwd=wd)
rows=[]
for opt in ['-O0','-O2']:
 cmd=out/'build.cmd'
 parts=['clang --target='+machine+'-pc-windows-msvc '+opt+' -c "'+str(base/f)+'" -o '+str(i)+'.obj' for i,f in enumerate(['neverd_eh_msvc.c','neverd_eh_msvc_'+machine+'.S'])]
 parts.append('cl /nologo /EHsc /MD /Feprobe.exe "'+str(base/'probe.cpp')+'" 0.obj 1.obj vcruntime.lib /link /INCREMENTAL:NO')
 cmd.write_text('@echo off\n'+'\nif errorlevel 1 exit /b 1\n'.join(parts)+'\n')
 run([cmd])
 for n in ([0,1,4] if arm else [0,1,4,2,3,5,6]):
  r=sp.run([str(out/'probe.exe'),str(n)],cwd=out,capture_output=True,timeout=40)
  text=r.stdout.decode(errors='replace').replace('\r\n','\n')
  want={0:'result 0 0 0\n',1:'cleanup\ncaught 42\nresult 1 99 1\n',4:'cleanup\nouter\n'}
  good=(r.returncode==0 and text==want[n]) if n in want else ((r.returncode&0xffffffff)==0xc0000409 and not text)
  row=dict(index=n,opt=opt,status=hex(r.returncode&0xffffffff),out=text,error=r.stderr.decode(errors='replace')[:250],match=good)
  print(row,flush=True);rows.append(row)
  (out/'results.json').write_text(json.dumps(rows,indent=2))
assert all(r['match'] for r in rows)
