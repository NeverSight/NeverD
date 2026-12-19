from entry import *
import equality as eq
def count(n):
 im=Image(n)
 record=rd(D/'joint-proofs'/(n+'.json'))['failed'][0]['record']
 c=record['candidate']; logs=[]
 code=eq.extended.replace("    if pc not in im.starts:return None","    log.append((pc,len(words),sum(v[0] is not None for v in words.values()),sum(v[0] is not None and isinstance(a,tuple) for (a,w),v in words.items())))\n    if pc not in im.starts:return None")
 env={'log':logs};exec(code,env)
 assert env['check'](im,c)
 top=max(logs,key=lambda x:x[2])
 print(n,top,[(j,logs[j]) for j in range(0,len(logs),160)][:10])
for n in ['saber','bonkswap','saber-decimals']:count(n)
