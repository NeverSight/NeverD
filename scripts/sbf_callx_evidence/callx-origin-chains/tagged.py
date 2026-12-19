"""Follow complete return-producing constructors rather than losing state at a helper."""
from chains import *
def tagged(k):
    r=before[k]['origin_audit']
    return r.get('field_offset')==0 and any(rec[1]=='load' and rec[3]==7 for rec in r['receiver']['chain'])
def prev(stage):
    return {(p.stem,c['candidate']['site']) for p in (V/stage).glob('*.json') for c in rd(p)['hits']}
ignore=prev('chain')
target={k for k in todo-ignore if tagged(k)}
def priority(im,goals):
 d=near(im,goals,235)
 alloc=near(im,memdefs(im),295,True)
 ways={}
 def add(pc,q):
    if pc in im.starts:ways[pc]=min(q,ways.get(pc,10**6))
 for pc,cost in d.items():
    op,a,b,o,i=im.ins[pc];callee=im.calls.get(pc)
    if op==0x18 and im.ins[pc+1][4]==1:
        addr=1<<32 | i&0xffffffff
        # Prioritize real inputs passing through error kind switches, not a guessed object.
        hint=any(im.ro(addr+j,1)==37 for j in (15,16))
        add(pc,cost-(340 if hint else 0))
        add(im.block(pc),cost-(220 if hint else -8))
    if callee is not None and callee in alloc and cost<112:
        block=im.block(pc)
        p=cost+min(alloc[callee],70)//2
        add(block,p);add(pc,p+25)
        for old in im.pred.get(block,[]):
            q=im.block(old)
            if 0<pc-q<85 and im.ins[old][0] not in (0x95,0x8d):add(q,p+28)
    if op==0x18 and im.ins[pc+1][4]==3 and cost<120:
        add(pc,cost+16);add(im.block(pc),cost+19)
 return sorted(ways,key=lambda pc:(ways[pc],pc))
def job(n):
 out=V/'tagged'/(n+'.json')
 if out.exists():return
 st=time.monotonic();assert fh(assets[n])==manifest[n]['sha256']
 goals={s for x,s in target if x==n}
 im=Image(n);roots=priority(im,goals)
 need={k for k in todo-ignore if k[0]==n}
 stats=[];cs=[]
 ds=ns.distances(im,goals,1700);ret=ns.retcost(im);leaves=cursor_leaf(im)
 for ix,(pts,cap,total) in enumerate(((roots[:16],2200,33500),(roots[16:64],875,34300),(roots[64:155],370,21000))):
    if not pts:continue
    sources=[(pc,[None]*10+[('f',0)],{},dict(source='returning_initializer'+str(ix))) for pc in pts]
    r=engine(need,limit=total)(im,sources,cap,ds,ret,leaves,set())
    cs+=r['candidates'];stats.append(r['stats'])
 rec=verify(im,cs,out.parent)
 save(out,dict(rec,engine=sha(script.encode()),roots=roots,stats=stats,candidates=cs))
 print(n,len(goals),len(roots),sum(r.get('states',0) for r in stats),len(cs),len({c['site'] for c in cs}),dict(rec['counts']),round(time.monotonic()-st,2),flush=True)
if __name__=='__main__':
 items=sorted({n for n,s in target},key=lambda n:(-sum(2 if before[j]['origin_audit']['receiver']['stop']=='call_result_or_clobber' else 1 for j in target if j[0]==n),n))
 print('programs',len(items),'tagged',len(target),flush=True)
 launch('tagged',job,sys.argv[1:] or items,2)
 print('added',len(prev('tagged')),flush=True)
