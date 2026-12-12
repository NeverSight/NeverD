from pathlib import Path
import re,sys,subprocess as sp,os,json,hashlib
vs=Path(os.environ['ProgramFiles(x86)'])/'Microsoft Visual Studio/Installer/vswhere.exe'
root=sp.check_output([str(vs),'-latest','-products','*','-property','installationPath'],text=True).strip()
base=Path(__file__).resolve().parent
out=Path(os.environ['RUNNER_TEMP'])/'check';out.mkdir()
rows=[]
for src in ('4high','4llvm','5high','5llvm'):
 for opt in ['-O0','-O2']:
  extra=' '.join(k for k in ['/DLLVMC' if src.endswith('llvm') else '', '/DFH4' if src.startswith('5') else ''] if k)
  # The full PE readonly section has edges to unrelated CRT routines.
  # Enforce that the linker drops it and fail if any such edge survives.
  refs=re.findall(r'extern unsigned char neverd_code_(sub_[0-9A-F]+)\[\]',(base/(src+'.c')).read_text())
  aliases=' '.join('/alternatename:'+r+'=unreachable_table_edge' for r in refs)
  cmd=out/'build.cmd'
  parts=['call "'+root+'\\Common7\\Tools\\VsDevCmd.bat" -arch=x64']
  parts+=['clang --target=x86_64-pc-windows-msvc '+opt+' -fno-strict-aliasing -fdata-sections -ffunction-sections -c "'+str(base/f)+'" -o '+str(i)+'.obj' for i,f in enumerate(['neverd_eh_msvc.c','neverd_eh_msvc_x86_64.S',src+'.c'])]
  parts+=['cl /nologo /EHsc /MD '+extra+' /Feprobe.exe "'+str(base/'main.cpp')+'" 0.obj 1.obj 2.obj vcruntime.lib /link /OPT:REF /INCREMENTAL:NO /MAP:probe.map '+aliases]
  cmd.write_text('@echo off\n'+'\nif errorlevel 1 exit /b 1\n'.join(parts)+'\n')
  row=dict(view=src,opt=opt,sha256=hashlib.sha256((base/(src+'.c')).read_bytes()).hexdigest(),match=False)
  r=sp.run(['cmd','/c',str(cmd)],cwd=out,text=True,stdout=sp.PIPE,stderr=sp.STDOUT,timeout=110)
  if r.returncode:row.update(error=r.stdout[-2200:])
  else:
   link_map=(out/'probe.map').read_text()
   assert 'sub_1400010F0' in link_map
   assert 'g_140003000_bytes' not in link_map and all(k not in link_map for k in refs)
   row['dropped_relocations']=len(refs)
   p=sp.run([str(out/'probe.exe')],cwd=out,capture_output=True,timeout=30)
   text=p.stdout.decode(errors='replace').replace('\r\n','\n')
   row.update(status=hex(p.returncode&0xffffffff),out=text,match=p.returncode==0 and '128 guarded catches and cleanup counts match' in text)
  print(row,flush=True);rows.append(row)
  (out/'results.json').write_text(json.dumps(rows,indent=2))
assert all(r['match'] for r in rows)
