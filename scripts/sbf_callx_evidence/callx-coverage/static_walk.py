"""Context search from actual local definitions. Do not introduce a callee or VM address by fiat."""
from variants import *
out=z/'static-walk'
runengine=engine2.replace('def alternatives','def local').replace("if not frames and pc not in dist or length>610", """if length>970 or (length>36 and not mem and not any(isinstance(v,int) and v>>32==1 for v in regs)):continue
      if length>970""").replace("length+len(run)<=530","length+len(run)<=990").replace("visits[pc]>=11","visits[pc]>=16").replace("len(frames)<9","len(frames)<10")
runengine=runengine.replace(' return mem.get((addr,w))',''' v=mem.get((addr,w))
 if v is None and w<8 and addr is not None:
  for (a,size),value in mem.items():
   if type(addr)!=type(a) or size<=w or not isinstance(value,int):continue
   d=addr-a if isinstance(a,int) else addr[1]-a[1]
   if 0<=d<=size-w:return (value>>(d*8))&((1<<(w*8))-1)
 return v''')
runengine=runengine.replace('if guest!=nxt and (mem or any(regs[6:10]))','if guest!=nxt and (nextmem or any(isinstance(x,int) and x>>32==1 for x in nextregs))')
runengine=runengine.replace('queue.append((v,rr,mm,fr,','queue.append((v,rr,mm,fr,')
exec(compile(runengine,'conditional-local-routes','exec'))
def seeds(im,need,dist):
 lits=roots(im);starts=set();goals={k for k in dist if dist[k]<85}
 for p,v in lits.items():
  pos=im.slot(v)
  if pos is not None and pos not in goals and dist.get(p,1000)>100:continue
  starts.add(p);b=im.block(p);starts.add(b)
  todo=[b];pre=set()
  while todo and len(pre)<6:
   bb=todo.pop()
   for x in im.pred.get(bb,[]):
    if im.ins[x][0] in (0x85,0x8d,0x95) or abs(x-p)>160:continue
    y=im.block(x)
    if y not in pre and y!=b:
     if any(im.ins[k][:3] in ((0xbf,1,10),(0xbf,2,10),(0xbf,3,10),(0xbf,4,10),(0xbf,5,10)) or im.ins[k][0] in (0x18,0x7b) for k in range(y,x) if k in im.starts):starts.add(y)
     pre.add(y);todo.append(y)
 regs=[None]*11;regs[10]=('f',0)
 return [(seed,regs,{},dict(source='verified_definition')) for seed in sorted(starts,key=lambda s:(dist.get(s,10000),s))]
def process(n):
 im=Image(n);need={s for x,s in left if x==n};dist=distances(im,need,730)
 starts=seeds(im,need,dist)
 prior=z/'variants-frontier'/(n+'.json')
 known={r['site'] for r in rd(prior)['hits']} if prior.exists() else set()
 raw=local(im,starts,820,dist)
 good={};bad=Counter()
 for c in sorted(raw['candidates'],key=lambda v:len(v['path'])):
  if c['site'] in good:continue
  proof=check(im,c)
  if not proof:bad['guard_or_target']+=1;continue
  assert im.slot(proof['expression_result'])==c['target']
  short=c['path']
  for j in range(len(short)-1,0,-1):
   if im.ins[short[j]][0]!=0x18 and short[j]!=im.block(short[j]):continue
   if v:=check(im,dict(c,path=short[j:])):
    short=short[j:];proof=v;break
  assert proof['literal_definitions'] or proof['image_reads']
  good[c['site']]=dict(c,path=short,root=short[0],independent=proof,mode='static')
 save(out/(n+'.json'),dict(sample=n,roots=len(starts),states=raw['stats']['states'],limited=raw['stats']['root_budget_exhausted'],candidates=len(raw['candidates']),bad=bad,hits=list(good.values()),overlap=sorted(good.keys()&known)))
 print(n,len(starts),raw['stats']['states'],len(raw['candidates']),len(good),len(good.keys()&known),flush=True)
if __name__=='__main__':
 for n in sys.argv[1:] or [n for n in sorted(ns) if not (out/(n+'.json')).exists()]:process(n)
