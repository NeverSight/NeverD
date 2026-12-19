"""Repair the unsatisfied arm with real matched callees. Use the shortened path only for choosing a
possible callee. Never accept an indirect edge or status without whole-path replay."""
from branch_rejoin import *
import inspect
import branch_rejoin as base_module
raw=checked[:checked.index('     solver=z3.SolverFor')] + '     return im.slot(val)\n' + checked[checked.index('    to=slots[j]'):]
lookup={};exec(compile(raw,'structural-choices-only','exec'),lookup)
def matched(im,path,index):
 v=path[index];jump=im.after[v]
 if len(jump)!=2 or jump[0]==jump[1]:return
 other=next(b for b in jump if b!=path[index+1])
 rejoin={};depth=0
 for at in range(index+1,min(len(path),index+275)):
  pc=path[at];op=im.ins[pc][0]
  if depth==0:rejoin.setdefault(pc,at)
  if op in (0x85,0x8d) and at+1<len(path) and path[at+1]!=pc+1:depth+=1
  if op==0x95:
   if depth==0:break
   depth-=1
 queue=deque([(other,(),())]);visits=Counter();hits=0;steps=0
 while queue and steps<920:
  pc,route,stack=queue.popleft();steps+=1
  if not stack and pc in rejoin:
   yield path[:index+1]+list(route)+path[rejoin[pc]:]
   hits+=1
   if hits>=7:break
   continue
  if pc not in im.starts or len(route)>156 or visits[pc,stack]>=5 or pc in route or pc==v:continue
  visits[pc,stack]+=1
  op=im.ins[pc][0]
  if op==0x95:
   if stack:queue.append((stack[-1],(*route,pc),stack[:-1]))
   continue
  if op in (0x85,0x8d) and len(stack)<3:
   guest=im.calls.get(pc)
   if op==0x8d:guest=lookup['check'](im,dict(path=path[:index+1]+list(route)+[pc],target=None))
   if guest is not None and guest in im.starts and guest!=pc+1:queue.append((guest,(*route,pc),(*stack,pc+1)))
  for to in im.after[pc]:queue.append((to,(*route,pc),stack))
base_module.detours=matched
base_module.alternates=z/'match-search'
base_module.confirm=z/'match-checks'
# Record the entire enumeration policy as the input fingerprint.
base_module.probe=probe+raw+inspect.getsource(matched)
if __name__=='__main__':
 action=sys.argv[1];assert action in ('walk','test');fn=rejoin if action=='walk' else certify_rejoin
 base_module.alternates.mkdir(exist_ok=True);base_module.confirm.mkdir(exist_ok=True)
 assert fh(worker)==rd('merge.json')['tested_worker']
 names=sys.argv[2:] or sorted({n for n,s in remaining})
 if not sys.argv[2:]:assert len(list(fcheck.glob('*.json')))==66
 with ProcessPoolExecutor(3 if action=='walk' else 2) as pool:list(pool.map(fn,names))
 assert fh(worker)==rd('merge.json')['tested_worker']
