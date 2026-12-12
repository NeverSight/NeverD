from pathlib import Path
import hashlib,json,platform,subprocess,sys,tarfile,tempfile,shlex
assert (platform.system(),platform.machine())==('Darwin','x86_64')
bundle,originals,evidence=map(lambda a:Path(a).resolve(),sys.argv[1:4]);evidence.mkdir(exist_ok=True)
def read(args):return subprocess.check_output(args,text=True,stderr=subprocess.DEVNULL).strip()
try:rosetta=read(['sysctl','-n','sysctl.proc_translated'])
except subprocess.CalledProcessError:rosetta='0'
assert rosetta=='0'
inputs=json.loads((originals/'receipt.json').read_text());receipt={'runner':{'kernel':read(['uname','-a']),'rosetta':rosetta,'clang':read(['clang','--version']),'rust':read(['rustc','+1.93.1','--version']),'link':read(['xcrun','--find','ld'])},'cases':{}}
def sha(data):return hashlib.sha256(data).hexdigest()
with tarfile.open(bundle,'r:gz') as t:
 m=json.load(t.extractfile('manifest.json'));receipt['originals_run_id']=m['originals_run_id'];receipt['translator']=m['translator'];receipt['bundle_hash']=sha(bundle.read_bytes())
 for k,case in sorted(m['cases'].items()):
  with tempfile.TemporaryDirectory() as cwd:
   d=Path(cwd);i={'verified_inputs':0,'checks':[]};receipt['cases'][k]=i
   try:
    key=case['source_artifact_case'];original=originals/key/'original';original.chmod(0o755);i['original_sha256']=sha(original.read_bytes());assert i['original_sha256']==inputs[key]['sha256']==case['original_sha256']
    for name,h in case['inputs'].items():
     path=Path(name);assert not path.is_absolute() and '..' not in path.parts;data=t.extractfile('blobs/'+h).read();assert sha(data)==h
     (d/name).parent.mkdir(parents=True,exist_ok=True);(d/name).write_bytes(data);i['verified_inputs']+=1
    for step in case['steps']:
     tool,args=step[0],step[1:];assert tool in ['rustc','clang']
     if tool=='rustc':args=['+1.93.1',*args]
     result=subprocess.run([tool,*args],cwd=d,capture_output=True)
     if result.returncode:
      raise RuntimeError(shlex.join([tool,*args])+'\n'+result.stdout.decode(errors='replace')+result.stderr.decode(errors='replace'))
    translated=d/'translated';i['translated_sha256']=sha(translated.read_bytes());variants={}
    for pos,reference in enumerate(inputs[key]['runs']):
     for role,exe in [('original',original),('translated',translated)]:
      proc=subprocess.run([str(exe),*reference['args']],cwd=d,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=60)
      variants[role]=(proc.returncode,proc.stdout,proc.stderr)
      (evidence/f'{k}-{pos}-{role}.txt').write_bytes(proc.stdout)
     for role in variants:
      (evidence/f'{k}-{pos}-{role}.stderr').write_bytes(variants[role][2])
     match=variants['original']==variants['translated'] and variants['original']==(reference['status'],reference['stdout'].encode(),reference['stderr'].encode())
     print(k,reference['args'],match,flush=True)
     i['checks'].append({'args':reference['args'],'original_status':variants['original'][0],'translated_status':variants['translated'][0],'exact_status_and_full_output_match':match})
    if not all(c['exact_status_and_full_output_match'] for c in i['checks']):raise RuntimeError('trace mismatch')
   except Exception as e:i['error']=str(e);print(k,i['error'],flush=True)
   finally:(evidence/'receipt.json').write_text(json.dumps(receipt,sort_keys=True,indent=2)+'\n')
assert len(receipt['cases'])==44 and not any('error' in c for c in receipt['cases'].values())
