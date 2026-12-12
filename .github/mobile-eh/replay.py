import json,os,platform,subprocess,tarfile
from pathlib import Path
assert platform.machine().lower() in ('arm64','aarch64'),platform.machine()
d=Path(os.environ['RUNNER_TEMP'])/'eh';d.mkdir()
with tarfile.open('.github/mobile-eh/fixtures.tar.gz') as t:t.extractall(d,filter='data')
rows=[]
for prog in sorted(d.glob('*.exe')):
 if prog.stem.startswith('control-'):
  for zero in [False, True]:
   q=subprocess.run([str(prog)]+(['clear'] if zero else []),stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=20)
   row=dict(profile=prog.stem,cleared=zero,status=q.returncode,output=q.stdout.decode(errors='replace').strip(),matched=(q.returncode==(0xc00000ff if zero else 0) and (zero or q.stdout.strip()==b'resumed=1')))
   print(row,flush=True);rows.append(row)
  continue
 if prog.stem.endswith('-original'):continue
 original=d/(prog.stem.split('-')[0]+'-original.exe')
 for args in [[],['crash']]:
  def run(path):
   p=subprocess.run([str(path),*args],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=50)
   return p.returncode,p.stdout.replace(b'\r\n',b'\n')
  a,b=run(original),run(prog)
  ok=a[0]==b[0]==(2 if args else 0) and (a[1].splitlines()[0]==b[1].splitlines()[0] if args else a[1]==b[1])
  record=dict(profile=prog.stem,args=args,original=a[0],translated=b[0],matched=ok,original_output=a[1].splitlines()[0].decode(errors='replace') if args else a[1].decode(errors='replace'),translated_output=b[1].splitlines()[0].decode(errors='replace') if args and b[1].splitlines() else b[1].decode(errors='replace'))
  print(record,flush=True);rows.append(record)
(d/'observations.json').write_text(json.dumps(dict(host=platform.platform(),machine=platform.machine(),runs=rows),indent=2))
assert len(rows)==32 and all(r['matched'] for r in rows)
