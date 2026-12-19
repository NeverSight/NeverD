"""Independent and native validation with per-origin omissions and no assumed earlier edges."""
from variants import *
import tempfile
# Keep the numeric checker independent of the search engine's frame vocabulary.
proof_env={}
exec(compile(checker.replace('timeout=1000','timeout=5000'),'strict-subword-checker','exec'),proof_env)
check=proof_env['check']
last_release=prev/'integrated-2d8dcdbeb725'
profiles={r['name']:r['profile'] for r in rd(last_release/'static-final/default-all72/report.json')['artifacts']}
def invoke(n,req,regs,cells,exe,label,folder):
 trace=z/req['trace'];path=req['path']
 args=[str(worker),str(exe),'--loader='+profiles[n]['loader'],'--cluster='+profiles[n]['cluster'],'--kind=callx-route','--path-slots='+','.join(map(str,path)),'--max-input-bytes=67108864','--max-output-bytes=536870912']
 if regs:
  args+=['--trace-registers='+str(trace),'--trace-program-id='+manifest[n]['program_id'],'--origin-step='+str(req['step']),'--origin-register='+','.join(map(str,regs))]
  if cells:args.append('--origin-words='+','.join(str(w[0]) for w in cells))
 with tempfile.TemporaryDirectory(dir=folder) as d0:
  dest=Path(d0)/'output.json'
  proc=subprocess.run([*args,'--output='+str(dest)],capture_output=True,timeout=60)
  result=dict(label=label,exit=proc.returncode,command=args)
  if proc.returncode:
   msgs=[json.loads(y) for y in proc.stdout.splitlines() if y.startswith(b'{')]
   result['error']=msgs[-1].get('details',{}).get('error') if msgs else proc.stderr.decode()[:400]
  else:
   j=rd(dest)
   assert j['path_slots']==path and j['callx_slot']==req['site'] and 'assumed_callback' not in j
   if regs:
    assert j['scope']=='conditional_on_projected_trace_origin_and_call_route'
    o=j['origin']
    assert o['step']==req['step'] and o['registers_sha256']==req['trace_sha256'] and o.get('registers',[o.get('register')])==regs
    result['observed']=o.get('observed_word_addresses',[])
   else:assert j['scope']=='conditional_on_call_route' and 'origin' not in j
   result.update(sha256=fh(dest),target=j.get('target_slot'))
  return result
def replay(f,folder):
 n=f.stem;obj=rd(f);assert obj['sample']==n
 checks=[]
 if not obj['hits']:return []
 im=Image(n)
 for c in obj['hits']:
  site=c['site'];assert c['mode']=='projection' and (n,site) in left
  src=index[c['trace_sha256']];tr=z/c['trace'];assert src['trace']==c['trace'] and n==src['sample'] and src['elf_sha256']==c['elf_sha256']
  for suf,dig in src['files'].items():assert fh(tr.with_suffix(suf))==dig
  exe=assets[n] if c['elf_sha256']==manifest[n]['sha256'] else z/'bank-programs'/(n+'.so')
  assert fh(exe)==tr.with_suffix('.exec.sha256').read_text()==c['elf_sha256']
  buf=tr.read_bytes();step=c['step'];pc=c['path'][0]
  assert struct.unpack_from('<Q',buf,96*step+88)[0]==pc
  actual=struct.unpack_from('<Q',buf,96*(step+1)+88)[0]
  assert c['path'][1]==c['alternate']!=actual==c['recorded_successor'] and set([actual,c['alternate']])==set(im.after[pc])
  assert check(im,c,buf)==c['independent'] and im.slot(c['independent']['expression_result'])==c['target'] and not check(im,c)
  cells,regs=c['prior_cells'],c['registers']
  assert regs and c['proof']==[observe(im,buf,step,a) for a,b in cells] and all(pf['value']==b for pf,(a,b) in zip(c['proof'],cells))
  full=invoke(n,c,regs,cells,exe,'full',folder);reps=[full]
  ok=full.get('target')==c['target'] and set(full.get('observed',[]))=={a for a,b in cells}
  if ok:
   reps.append(invoke(n,c,[],[],exe,'no_origin',folder))
   for reg in regs:
    if len(regs)>1:reps.append(invoke(n,c,[r for r in regs if r!=reg],cells,exe,'no_r'+str(reg),folder))
   for a,b in cells:reps.append(invoke(n,c,regs,[(k,v) for k,v in cells if k!=a],exe,'no_word'+str(a),folder))
   ok=all(v.get('target')!=c['target'] for v in reps[1:])
  checks.append(dict(sample=n,slot=site,numeric=c['target'],accepted=ok,proof=str(f.relative_to(z)),proof_hash=fh(f),results=reps))
  print(n,site,c['target'],ok,len(reps),full.get('error',''),flush=True)
 save(folder/(n+'.json'),checks)
 return checks
def main():
 initial=fh(worker)
 folder=z/'rechecks'/initial[:16];folder.mkdir(exist_ok=True,parents=True)
 files=[f for f in sorted((z/os.environ.get('CHECK_GROUP','variants-frontier')).glob('*.json')) if not sys.argv[1:] or f.stem in sys.argv[1:]]
 res=[]
 for f in files:res.extend(replay(f,folder))
 assert len(set((c['sample'],c['slot']) for c in res))==len(res)
 assert initial==fh(worker)
 stats=Counter('accepted' if r['accepted'] else 'inconclusive' for r in res)
 save(folder/'replay.json',dict(worker_sha256=initial,summary=stats,checks=res,requests=sum(len(r['results']) for r in res)))
 print(stats,flush=True)
if __name__=='__main__':main()
