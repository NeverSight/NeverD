from pathlib import Path
import argparse,hashlib,json,os,platform,subprocess,tarfile,tempfile
p=argparse.ArgumentParser();p.add_argument('host',choices=['arm','intel']);p.add_argument('bundle',type=Path);p.add_argument('evidence',type=Path);o=p.parse_args()
o.evidence.mkdir(parents=True,exist_ok=True)
host=platform.system(),platform.machine()
expected=('Linux','aarch64') if o.host=='arm' else ('Darwin','x86_64')
assert host==expected,(host,expected)
def sha(data):return hashlib.sha256(data).hexdigest()
def cmd(args,cwd=None):
 r=subprocess.run(args,cwd=cwd,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
 return r.returncode,r.stdout.decode(errors='replace')
def read(args):return subprocess.check_output(args,text=True).strip()
def execute(exe,args,cwd):
 r=subprocess.run([str(exe),*args],cwd=cwd,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=90)
 return (r.returncode,r.stdout.decode(errors='replace'))
receipt={'runner':{'uname':read(['uname','-a']),'runner_arch':os.environ.get('RUNNER_ARCH'),'compiler':read(['clang','--version']),'native_page_bytes':read(['getconf','PAGESIZE'])},'bundle_sha256':sha(o.bundle.read_bytes()),'cases':{}}
if o.host=='intel':
 try:translation=read(['sysctl','-n','sysctl.proc_translated'])
 except subprocess.CalledProcessError:translation='0'
 assert translation=='0',translation
 receipt['runner'].update({'rosetta':translation,'macOS':read(['sw_vers'])})
with tarfile.open(o.bundle,'r:gz') as tar:
 manifest=json.loads(tar.extractfile('manifest.json').read())
 assert manifest['arch']==o.host
 receipt['translator']=manifest['translator'];receipt['go']=manifest['go']
 for name,c in sorted(manifest['cases'].items()):
  with tempfile.TemporaryDirectory() as tmp:
   wd=Path(tmp);item={'inputs_verified':0,'checks':{},'original_sha256':c['files']['original']};receipt['cases'][name]=item
   try:
    for path,expected_hash in c['files'].items():
     rel=Path(path);assert not rel.is_absolute() and '..' not in rel.parts
     blob=tar.extractfile('blobs/'+expected_hash).read();assert sha(blob)==expected_hash
     file=wd/path;file.parent.mkdir(parents=True,exist_ok=True);file.write_bytes(blob)
     item['inputs_verified']+=1
    original=wd/'original';original.chmod(0o755)
    item['original_format']=read(['file','-b',str(original)])
    assert ('ARM aarch64' in item['original_format'] if o.host=='arm' else 'Mach-O 64-bit executable x86_64' in item['original_format'])
    for step in c['steps']:
     status,output=cmd(['clang',*step],cwd=wd)
     if status:raise RuntimeError(f'clang {step} -> {status}\n{output}')
    translated=wd/'translated'
    item['translated_sha256']=sha(translated.read_bytes())
    item['translated_format']=read(['file','-b',str(translated)])
    for mode,args,want_status in [('ordinary',[],0),('crash',['crash'],2)]:
     original_status,original_text=execute(original,args,wd)
     translated_status,translated_text=execute(translated,args,wd)
     expected=original_text if not args else original_text.partition('\n')[0]
     observed=translated_text if not args else translated_text.partition('\n')[0]
     (o.evidence/(name+'-'+mode+'-original.txt')).write_text(original_text)
     (o.evidence/(name+'-'+mode+'-translated.txt')).write_text(translated_text)
     matched=original_status==translated_status==want_status and expected==observed and bool(expected)
     item['checks'][mode]={'original_status':original_status,'translated_status':translated_status,'exact_output_or_crash_line_matches':matched}
     if not matched:raise RuntimeError(f'{mode} differed: {original_status} vs {translated_status}; {expected!r} vs {observed!r}')
    print(name,'native original and translated C match',flush=True)
   except Exception as e:
    item['error']=str(e)
    print(name,str(e),flush=True)
   finally:(o.evidence/'receipt.json').write_text(json.dumps(receipt,indent=2,sort_keys=True)+'\n')
assert len(receipt['cases'])==10 and all('error' not in c for c in receipt['cases'].values()),'inspect receipt.json and captured traces'
