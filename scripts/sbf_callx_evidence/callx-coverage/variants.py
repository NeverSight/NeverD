"""Keep distinct branch/loop histories, not just the shortest path to each instruction."""
from search import *
out=z/'variants-frontier'
prior=(prev/'alt_paths.py').read_text()
block=prior[prior.index('checker=checker.replace'):prior.index("exec(compile(checker,") if "exec(compile(checker," in prior[:prior.index("checker=checker.replace")] else len(prior)]
checker=src
exec(prior[prior.index('checker=checker.replace'):prior.index("exec(compile(checker,'narrow-reads")])
exec(compile(checker,'subword-guards','exec'))
engine2=engine.replace('def explore','def alternatives').replace("key=(pc,guest);old=best.get(key)", """key=(pc,guest,tuple(u for u in path[-94:] if len(im.after[u])>1 or im.ins[u][0] in (0x85,0x8d)))
          old=best.get(key)""").replace('if old is None or len(path)<len(old','if (old is None and hit[pc]<44) or (old is not None and len(path)<len(old').replace("['path']):\n           best[key]", "['path'])):\n           if old is None:hit[pc]+=1\n           best[key]")
exec(compile(engine2,'variant-walk','exec'))
def reduce_req(im,c,data):
 pf=check(im,c)
 if pf:return dict(site=c['site'],target=c['target'],path=c['path'],independent=pf,mode='frozen')
 pf=check(im,c,data)
 if not pf:return
 candidate=dict(c)
 small=dict(c,prior_cells=[(a,v) for a,v in c['prior_cells'] if a in pf['projected_inputs']])
 if check(im,small,data):candidate=small
 for kind in ('registers','prior_cells'):
  for value in candidate[kind][:]:
   if kind=='registers' and len(candidate[kind])==1:break
   alt=dict(candidate);alt[kind]=[v for v in candidate[kind] if v!=value]
   if check(im,alt,data):candidate=alt
 proof=[observe(im,data,c['step'],a) for a,v in candidate['prior_cells']]
 assert all(pf0 and pf0['value']==v for pf0,(a,v) in zip(proof,candidate['prior_cells']))
 pf=check(im,candidate,data)
 assert pf and im.slot(pf['expression_result'])==c['target']
 return dict(candidate,independent=pf,proof=proof,mode='projection')
def examine(n):
 f1=z/'frontier'/(n+'.json');r1=rd(f1)
 if not r1['candidates']:return
 im=Image(n);need={s for x,s in left if x==n};dist=distances(im,need)
 traces=[tr for tr in index.values() if tr['sample']==n];seeds,ctr=origins(im,dist,traces)
 seeds=[s for s in seeds if dist[s[-1]['alternate']]<125]
 raw=alternatives(im,seeds[:500],720,dist)
 stats=Counter();good={};last=None
 for c in sorted(r1['hits']+sorted(raw['candidates'],key=lambda t:len(t['path'])),key=lambda c:c['site']):
  if c['site'] in good:continue
  if c.get('trace')!=last:last=c.get('trace');data=(z/last).read_bytes() if last else None
  if (r:=reduce_req(im,c,data if last else None)):good[c['site']]=r
  else:stats['discarded']+=1
 save(out/f1.name,dict(sample=n,stats=stats,choices=len(raw['candidates']),hits=list(good.values())))
 print(n,len(raw['candidates']),len(r1['hits']),len(good),stats,flush=True)
if __name__=='__main__':
 names=sys.argv[1:] or [f.stem for f in sorted((z/'frontier').glob('*.json')) if rd(f)['candidates'] and not (out/f.name).exists()]
 for n in names:examine(n)
