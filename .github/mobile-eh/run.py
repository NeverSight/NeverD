from pathlib import Path
import re,sys,subprocess as sp,os,json,hashlib
vs=Path(os.environ['ProgramFiles(x86)'])/'Microsoft Visual Studio/Installer/vswhere.exe'
root=sp.check_output([str(vs),'-latest','-products','*','-property','installationPath'],text=True).strip()
base=Path(__file__).resolve().parent
out=Path(os.environ['RUNNER_TEMP'])/'check';out.mkdir(exist_ok=True)
rows=[]
for src in ('4high','4llvm','5high','5llvm'):
 for opt in ['-O0','-O2']:
  extra=' '.join(k for k in ['/DLLVMC' if src.endswith('llvm') else '', '/DFH4' if src.startswith('5') else ''] if k)
  # Internal linkage and dead data elimination for a standalone test.
  # Only remove a self-referencing PE readonly section if no other user
  # exists anywhere in the emitted IR. Keep the original C and all functions.
  ir='@g_140003000_bytes'
  if sys.argv[1:]==['prune']:
   lines=Path('unit.ll').read_bytes().splitlines(keepends=True)
   dead=[l for l in lines if ir.encode() in l]
   assert len(dead)==1 and dead[0].startswith((ir+' = ').encode())
   Path('unit.ll').write_bytes(b''.join(l for l in lines if l!=dead[0]))
   sys.exit(0)
  cmd=out/'build.cmd'
  parts=['call "'+root+'\\Common7\\Tools\\VsDevCmd.bat" -arch=x64']
  parts+=['clang --target=x86_64-pc-windows-msvc '+opt+' -fno-strict-aliasing -fdata-sections -ffunction-sections -c "'+str(base/f)+'" -o '+str(i)+'.obj' for i,f in enumerate(['neverd_eh_msvc.c','neverd_eh_msvc_x86_64.S',src+'.c'])]
  if src.endswith('high'):
   parts[-1]=parts[-1].replace(' -c ', ' -S -emit-llvm ').replace('2.obj','unit.ll')
   parts+=['python "'+str(base/'run.py')+'" prune','clang --target=x86_64-pc-windows-msvc '+opt+' -c unit.ll -o 2.obj']
  parts+=['cl /nologo /EHsc /MD '+extra+' /Feprobe.exe "'+str(base/'main.cpp')+'" 0.obj 1.obj 2.obj vcruntime.lib /link /OPT:REF /INCREMENTAL:NO /MAP:probe.map ']
  cmd.write_text('@echo off\n'+'\nif errorlevel 1 exit /b 1\n'.join(parts)+'\n')
  row=dict(view=src,opt=opt,sha256=hashlib.sha256((base/(src+'.c')).read_bytes()).hexdigest(),match=False)
  r=sp.run(['cmd','/c',str(cmd)],cwd=out,text=True,stdout=sp.PIPE,stderr=sp.STDOUT,timeout=110)
  if r.returncode:row.update(error=r.stdout[-2200:])
  else:
   link_map=(out/'probe.map').read_text()
   assert 'sub_1400010F0' in link_map
   assert 'g_140003000_bytes' not in link_map 
   row['unused_image_section_removed']=src.endswith('high')
   p=sp.run([str(out/'probe.exe')],cwd=out,capture_output=True,timeout=30)
   text=p.stdout.decode(errors='replace').replace('\r\n','\n')
   row.update(status=hex(p.returncode&0xffffffff),out=text,match=p.returncode==0 and '128 guarded catches and cleanup counts match' in text)
  print(row,flush=True);rows.append(row)
  (out/'results.json').write_text(json.dumps(rows,indent=2))
assert all(r['match'] for r in rows)
