from entry import *
import equality as eq
def step(n):
 im=Image(n)
 record=rd(D/'joint-proofs'/(n+'.json'))['failed'][0]['record']
 c=record['candidate']; logs=[]
 code=eq.extended.replace("    if pc not in im.starts:return None","    log.append([r[0] for r in regs])\n    if pc not in im.starts:return None")
 env={'log':logs};exec(code,env)
 assert env['check'](im,c)
 native=[]
 for line in (E/(n+'.reg')).read_text().splitlines():
    if not line.startswith('REG '):continue
    tag,j,pc,*regs=line.split()
    assert int(j)==len(native) and c['path'][int(j)]==int(pc)
    native.append([tuple(map(int,r.split(':'))) for r in regs])
 assert native
 anchor=sum(native[0][10][1:])
 def decode(r):
    k,x,y=r
    if k==1:return x
    if k==2:return ('frame',x+y-anchor)
    return None
 bad=set();diff=[]
 for i,(a,b) in enumerate(zip(logs,native)):
    for reg in range(11):
        if a[reg]!=None and a[reg]!=decode(b[reg]):
            if reg not in bad:diff.append((i,c['path'][i-1],im.render(c['path'][i-1]),reg,a[reg],b[reg],native[i-1][im.ins[c['path'][i-1]][2]]))
            bad.add(reg)
        else:bad.discard(reg)
 print(n,'native',len(native),'diff',len(diff),'incorrect',bad)
 for k in diff[:5]+(diff[-2:] if len(diff)>5 else []):print(k)
 save(E/(n+'.differences.json'),diff)
for n in ['saber','bonkswap','aquifer','meteora-dlmm']:step(n)
