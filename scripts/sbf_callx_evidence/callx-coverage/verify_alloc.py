"""Separate numerical and native validation of static paths. No injected initial registers, cursor, tables or callback."""
from heap_routes import *
from prove_origins import invoke
from shape_audit import src as shape,ctx
from concurrent.futures import ProcessPoolExecutor
import itertools
# Strengthen the independent SMT replay. Validate mapped constant accesses, reject stores into the program,
# disallow invalid stack offsets, and preserve the actual scalar expression for repeated reads.
checked=shape.replace(' def no(step,tag)', ''' accesses=[];firstreads={}
 def admit(a,x,w,write,pc):
    if isinstance(a,int):
     if not write and im.ro(a,w)!=None:return True
     if not ((3<<32)<=a<=(3<<32)+32768-w or (4<<32)<=a<=(5<<32)-w or (2<<32)<=a<=(3<<32)-w):return False
     if (a>>32)==3:accesses.append([pc,'W' if write else 'R',a,w])
    if isinstance(a,tuple):
     offset=a[1]
     if not -4096<=offset<=stride*len(frames)-w or offset%stride<stride-4096 or offset%stride>stride-w:return False
    return True
 def no(step,tag)''')
checked=checked.replace("    a,b,x=no(step,'load');return a,shrink(b,8*w),x","""    a,b,x=no(step,'load')
    if isinstance(addr,int) and addr>>32==3:b=firstreads.setdefault((addr,w),b)
    return a,shrink(b,8*w),x""")
checked=checked.replace("     base,_,dep=regs[s];regs[d]=load(plus(base,off),w//8,idx,dep)", """     base,expr,dep=regs[s]
     if not admit(plus(base,off),expr+off,w//8,False,pc):return None
     regs[d]=load(plus(base,off),w//8,idx,dep)""")
checked=checked.replace("     overlap(words,addr,width)","""     if not admit(addr,regs[d][1]+off,width,True,pc):return None
     # Partial stores and unknown destinations cannot validate cached first reads.
     overlap(firstreads,addr,width)
     overlap(words,addr,width)""")
checked=checked.replace('      opaque.append(pc)','      opaque.append(pc);firstreads.clear()')
checked=checked.replace('return dict(expression_result=val','return dict(heap_operations=accesses,expression_result=val')
assert checked.count('admit(')==3 and 'heap_operations' in checked
env={};exec(compile(checked,'mapped-branch-recheck','exec'),env)
prove=env['check']
# Elide one matched callee body, not a jump into a different function. Rely only on the shared
# normal-return clobber policy. The remaining route must no longer establish the same edge.
def controls(im,c,preferred):
 path=c['path'];st=[];cuts=[]
 for i,pc in enumerate(path[:-1]):
  op=im.ins[pc][0];to=path[i+1]
  if op in (0x85,0x8d) and pc+1!=to:st.append((i,pc,to))
  if op==0x95:
   assert st
   j,origin,guest=st.pop()
   assert origin+1==to
   cuts.append((int(guest not in preferred),i-j,j,i))
 for _,_,j,i in sorted(cuts):
  yield 'opaque_return_at_'+str(path[j]),dict(c,path=path[:j+1]+path[i+1:])
 for i,pc in enumerate(path[:-1]):
  if not i or im.ins[path[i-1]][0]==0x18:yield 'omit_prefix_through_'+str(pc),dict(c,path=path[i+1:])
def test_candidate(im,c,preferred,folder):
 n=im.n;s=c['site'];target=c['target'];assert c['path'][0]==c['root'] and c['path'][-1]==s
 assert (n,s) in wanted and not any(k in c for k in ('assumed_callback','origin','trace','registers','prior_cells'))
 proof=prove(im,c)
 if proof is None or im.slot(proof['expression_result'])!=target:return 'guard_or_memory',None
 base=ctx['check'](im,c)
 assert base and all(proof[k]==val for k,val in base.items())
 assert proof['literal_definitions'] or proof['image_reads']
 req=dict(c,trace='')
 full=invoke(n,req,[],[],assets[n],'full',folder)
 if full['exit'] or full.get('target')!=target:return 'worker_unproved',dict(candidate=c,full=full)
 for label,ctl in controls(im,c,preferred):
  if prove(im,ctl) or ctx['check'](im,ctl):continue
  control=invoke(n,dict(ctl,trace=''),[],[],assets[n],label,folder)
  if control.get('target')==target or not (control['exit']==0 or control['exit']==1 and (control.get('error') or '').startswith('unproven call edge at slot ')):continue
  assert all(not p.startswith(('--assume-','--origin-','--trace-')) for r in (full,control) for p in r['command'])
  return 'passed',dict(candidate=c,independent=proof,full=full,control=control)
 return 'no_valid_control',dict(candidate=c,full=full)
def run_one(n,source=heapdir,folder=z/'allocation-checks',engine=engineh,exclude=frozenset()):
 f=source/(n+'.json');output=folder/f.name;wid=rd('merge.json')['tested_worker']
 if output.exists():
  o=rd(output);assert o['source_sha256']==fh(f) and o['worker_sha256']==wid and o['checker_sha256']==sha(checked.encode());return
 rec=rd(f);assert rec['engine_sha256']==sha(engine.encode()) and rec['sample']==n and rec['source_ledger']==bound['ledger_sha256']
 groups=defaultdict(list)
 for b in rec['out']:
  for c in b['candidates']:
   if (n,c['site']) not in exclude:groups[c['site']].append(c)
 rows=[];stats=Counter();failed=[]
 if groups:
  im=Image(n);preferred=cursor_leaf(im);assert manifest[n]['sha256']==fh(assets[n])
  for s,candidates in sorted(groups.items()):
   seen=set()
   for c in sorted(candidates,key=lambda c:len(c['path'])):
    key=tuple(c['path'])
    if key in seen:continue
    seen.add(key)
    outcome,res=test_candidate(im,c,preferred,folder);stats[outcome]+=1
    if outcome=='passed':
     rows.append(res);break
    if res:failed.append(dict(reason=outcome,**res))
 save(output,dict(sample=n,worker_sha256=wid,source_sha256=fh(f),checker_sha256=sha(checked.encode()),sites=len(groups),stats=stats,hits=rows,negative=failed))
 if groups:print(n,len(groups),dict(stats),flush=True)
if __name__=='__main__':
 (z/'allocation-checks').mkdir(exist_ok=True)
 hashes=rd('merge.json');assert fh(worker)==hashes['tested_worker']
 names=sys.argv[1:] or sorted({n for n,s in wanted},key=lambda n:-(heapdir/(n+'.json')).stat().st_size)
 with ProcessPoolExecutor(2) as pool:list(pool.map(run_one,names))
 assert fh(worker)==hashes['tested_worker']
