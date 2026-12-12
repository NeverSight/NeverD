import hashlib,os,platform,json,subprocess,re
from pathlib import Path
target='aarch64-pc-windows-msvc';rust=['rustc','+1.93.1','--target',target,'-C','debuginfo=2','-C','overflow-checks=no']
assert platform.machine().lower() in ('arm64','aarch64')
d=Path(os.environ['RUNNER_TEMP'])/'verify';d.mkdir()
inputs=Path(__file__).resolve().parent
originals=Path('originals').resolve()
manifest=json.loads((originals/'receipt.json').read_text());src=inputs/'fixture.rs'
def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest()
assert sha(src)==manifest['source_sha']
def observe(exe,args):
 r=subprocess.run([exe,*args],timeout=30,capture_output=True)
 return dict(status=r.returncode,stdout=r.stdout.decode(errors='strict'),stderr=r.stderr.decode(errors='strict'))
def version(args):return subprocess.check_output(args,text=True)
rows=[]
detail=dict(machine=platform.machine(),os=platform.platform(),rust=version(['rustc','+1.93.1','-vV']),clang=version(['clang','--version']),source_sha=sha(src),cases=rows)
assert detail['rust']==manifest['rustc']
for name in ['abort0','abort2','unwind0','unwind2']:
 org=originals/(name+'.exe'); assert sha(org)==manifest['cases'][name]['sha256']
 for v in ['high','llvm']:
  folder=inputs/name/v
  c_files=sorted(folder.glob('*.c'));assert c_files
  rec=dict(view=v,case=name,original=sha(org),inputs={f.name:sha(f) for f in c_files},runs=[]);rows.append(rec)
  if name.startswith('unwind'):
   rec['refusal']=any('#error "Microsoft C++ exception dispatch requires an ARM64 funclet bridge"' in f.read_text() for f in c_files)
   assert rec['refusal']
   continue
  for level in ['0','2']:
   b=d/(name+'-'+v+'-'+level);b.mkdir()
   link=rust+['-C','opt-level='+name[-1],'-C','panic=abort','--cfg','translated',src,'-o',b/'translated.exe']
   for f in c_files:
    text=re.sub(r'/\*.*?\*/','',f.read_text(),flags=re.S)
    (b/f.name).write_text(text)
    obj=b/(f.stem+'.obj')
    subprocess.run(['clang','--target='+target,'-std=c11','-O'+level,'-fno-strict-aliasing','-ffreestanding','-c',b/f.name,'-o',obj],check=True)
    link+=['-C','link-arg='+str(obj)]
   subprocess.run(link,check=True)
   for args in [[],['panic']]:
    a=observe(org,args);z=observe(b/'translated.exe',args)
    ok=a==z and a['status']==(0xc0000409 if args else 0)
    rec['runs'].append(dict(args=args,level=level,expected=a,translated=z,binary=sha(b/'translated.exe'),matched=ok));print(name,v,level,args,a,z,ok,flush=True)
  (d/'receipt.json').write_text(json.dumps(detail,indent=2))
(d/'receipt.json').write_text(json.dumps(detail,indent=2))
assert sum(t['matched'] for r in rows for t in r['runs'])==16
