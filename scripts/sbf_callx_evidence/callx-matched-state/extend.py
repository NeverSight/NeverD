"""Recompute continuations and repair conflicting guards only via whole-path replay."""
from forks import *
from branch_match import fix
from functools import partial
def selected(folders,n):
 for folder in folders:
  file=W/(folder+'-checks')/(n+'.json')
  if file.exists():
   o=rd(file);assert o['worker_sha256']==summary['worker_sha256']
   for p in o['hits']:
    assert p['full']['target']==p['candidate']['target'] and p['control'].get('target')!=p['full']['target']
    yield p['candidate']
def excluded(folders):
 return {(n,c['site']) for n in programs for c in selected(folders,n)}
def prep(stage):
 src=W/(stage+'-search');dest=W/(stage+'-checks')
 src.mkdir(exist_ok=True);dest.mkdir(exist_ok=True)
 return src,dest
def repair(n,name,sources,skip):
 to=W/(name+'-search')/(n+'.json')
 if to.exists():return
 trials=defaultdict(list)
 for source in sources:
  f=W/(source+'-search')/to.name
  if f.exists():
   for row in rd(f)['out']:
    for c in row['candidates']:
     if (n,c['site']) not in skip:trials[c['site']].append(c)
 out=[];count=0
 if trials:
  im=Image(n)
  for s,cs in sorted(trials.items()):
   known=set()
   for c in sorted(cs,key=lambda x:len(x['path']))[:12]:
    good,it=fix(im,c,known,19);count+=it
    if good:out.append(good);break
 save(to,dict(sample=n,previous=fh(ledger_path),count=count,out=[dict(candidates=out)]))
 if trials:print(n,len(trials),count,len(out),flush=True)
def again(n,name,sources,skip):
 import forks as f
 f.search=W/(name+'-search')
 f.references=lambda word:sorted({tuple(c['path']) for c in selected(sources,word)})
 f.env['pending']=pending-skip
 f.explore(n)
def launch(name,action,sources):
 src,dest=prep(name);skip=excluded(sources)
 fn=partial(dict(repair=repair,again=again)[action],name=name,sources=sources,skip=skip)
 batch(fn,programs,2)
 batch(partial(verify,srcdir=src,outdir=dest,skip=skip),programs)
 print(name,len(excluded([name])-skip),flush=True)
if __name__=='__main__':launch(sys.argv[1],sys.argv[2],sys.argv[3:])
