from pathlib import Path
import hashlib,json,os,platform,subprocess,sys,tarfile,tempfile
bundle=Path(sys.argv[1]);evidence=Path(sys.argv[2]);evidence.mkdir(exist_ok=True)
assert (platform.system(),platform.machine())==('Linux','aarch64')
receipt={'kernel':subprocess.check_output(['uname','-a'],text=True).strip(),'bundle_sha256':hashlib.sha256(bundle.read_bytes()).hexdigest(),'cases':{}}
with tarfile.open(bundle,'r:gz') as t,tempfile.TemporaryDirectory() as stage:
 plans=json.load(t.extractfile('manifest.json'));root=Path(stage)
 for name,rows in plans.items():
  receipt['cases'][name]=items=[]
  for i,row in enumerate(rows):
   values={};item=dict(row);items.append(item)
   for role in ['original','translated']:
    h=row[role];exe=root/h
    if not exe.exists():
     blob=t.extractfile('blobs/'+h).read();assert hashlib.sha256(blob).hexdigest()==h
     exe.write_bytes(blob);exe.chmod(0o755)
    fmt=subprocess.check_output(['file','-b',str(exe)],text=True);assert 'ARM aarch64' in fmt,fmt
    result=subprocess.run([str(exe),*row['args']],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=40)
    (evidence/(f'{name}-{i}-{role}.txt')).write_bytes(result.stdout)
    item[role+'_status']=result.returncode;values[role]=(result.returncode,result.stdout)
   item['match']=values['original']==values['translated'] and values['original'][0]==row['expected_status']
   print(name,row['route'],row['args'],item['match'],flush=True)
   (evidence/'receipt.json').write_text(json.dumps(receipt,sort_keys=True,indent=2)+'\n')
assert sum(len(x) for x in receipt['cases'].values())==18 and all(r['match'] for v in receipt['cases'].values() for r in v)
