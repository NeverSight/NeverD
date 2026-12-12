from pathlib import Path
import subprocess
def reachable(cc,nm,p,driver,flags=()):
 def compile(source):
  obj=p/(Path(source).stem+'.o')
  subprocess.run(cc+['-fno-strict-aliasing',*flags,'-I',str(p/'support'),'-c',str(source),'-o',str(obj)],cwd=p,check=True)
  return obj
 def names(obj,args):
  return {s.strip() for s in subprocess.check_output([nm,'-j',*args,str(obj)],text=True).splitlines() if s.strip()}
 root=compile(driver)
 units=[compile(c) for c in sorted(p.glob('unit*.c'))]
 providers={s:o for o in units for s in names(o,['--defined-only','--extern-only'])}
 picked={root}; pending=[root]
 while pending:
  for name in names(pending.pop(),['--undefined-only']):
   if name in providers and providers[name] not in picked:
    obj=providers[name];picked.add(obj);pending.append(obj)
 return sorted(picked)
