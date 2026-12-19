from before import *
from bisect import bisect_right
def near(im,goals,amount=70,allow=False):
 d=dict.fromkeys(goals,0);q=deque(goals)
 while q:
    pc=q.popleft()
    if d[pc]>=amount:continue
    for x in [*im.pred.get(pc,()),*(im.direct.get(pc,()) if allow else ())]:
        if x not in d:
            d[x]=d[pc]+1;q.append(x)
 return d
def memdefs(im):
 return [p for p in sorted(im.starts) if im.ins[p][0]==0x18 and im.ins[p][4]==0 and im.ins[p+1][4]==3]
def expr(im,pc):
 a,m,d,s,o,i,t=im.render(pc)
 if m=='lddw':return f'{a}:r{d}={hex((im.ins[pc+1][4]<<32)|(im.ins[pc][4]&0xffffffff))}'
 if m=='call':return f'{a}:call {t}'
 if m.startswith('ldx'):return f'{a}:r{d}=[r{s}{o:+}]'
 if m.startswith('stx'):return f'{a}:[r{d}{o:+}]=r{s}'
 return f'{a}:{m}({d},{s},{o},{i})'
def show(im,a,b):print(' '.join(expr(im,k) for k in range(a,b) if k in im.starts))
if __name__=='__main__':
 for n in sys.argv[1:]:
    im=Image(n);defs=memdefs(im);get=near(im,defs,165,True)
    print(n,'cursors',len(defs),'aligned entries',len(im.entries&get.keys()))
    print('common',Counter((t,get.get(t)) for p,t in im.calls.items() if t in get).most_common(8))
    a=sorted(s for x,s in both if x==n)
    for s in a[:25]:
        d=near(im,[s],85)
        obs=sorted((d[p],p,t,get.get(t)) for p,t in im.calls.items() if p in d)
        print(s,front[n,s]['field_byte'],obs[:3])
    if n=='perena':
        print('callee',im.calls[89576]);show(im,im.calls[89576],im.calls[89576]+43)
