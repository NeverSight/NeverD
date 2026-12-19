from entry import *
import equality as eq
def trace(n):
 im=Image(n)
 record=rd(D/'joint-proofs'/(n+'.json'))['failed'][0]['record']
 c=record['candidate']
 err=record['full'].get('error') or str(c['site'])
 stop=int(err.split()[-1])
 seq=c['path'];where=seq.index(stop)
 print(n,c['root'],where,stop)
 log=[]
 code=eq.extended.replace("    if pc not in im.starts:return None","    log.append([r[0] for r in regs])\n    if pc not in im.starts:return None")
 env={'log':log};exec(code,env)
 assert env['check'](im,c)
 with open(E/(n+'.txt'),'w') as f:
    for j,pc in enumerate(seq[:where+1]):
        op,d,s,o,i=im.ins[pc]
        mn,k,form,w,e=im.op[op]
        def fmt(a):return '-' if a==None else 'f'+str(a[1]) if isinstance(a,tuple) else hex(a)
        dif=[f'r{ix}={fmt(v)}' for ix,v in enumerate(log[j+1] if j<len(log)-1 else []) if v!=log[j][ix]]
        print(f'{j} {pc:6} {mn:8} {d} {s} {o} {i}  '+(' '.join(dif))+(f' base={fmt(log[j][s if k=="Load" else d])}' if k in ("Load","Store") else ""),file=f)
for n in ['saber','bonkswap','aquifer','meteora-dlmm']:trace(n)
