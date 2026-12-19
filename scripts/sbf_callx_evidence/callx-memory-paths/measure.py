from entry import *
import subprocess, time
from profiling import request
def probe(n):
 r=rd(D/'joint-proofs'/(n+'.json'))['failed'][0]['record']
 cmd=r['full']['command'];assert cmd[:2]==[str(worker),str(assets[n])]
 assert cmd[4]=='--kind=callx-route' and cmd[5]=='--path-slots='+','.join(map(str,r['candidate']['path']))
 result=subprocess.run([*cmd,'--output='+str(E/(n+'.meter-output.json'))],capture_output=True,timeout=25)
 (E/(n+'.reg')).write_bytes(result.stderr)
 print(n,result.returncode,len(result.stderr),flush=True)
if __name__=='__main__':
 for n in ('saber','bonkswap','aquifer','meteora-dlmm'):probe(n)
 with (E/'lifinity.meter').open('wb') as f:
    cmd=request('conditional','lifinity-v1')
    assert cmd[:2]==[str(worker),str(assets['lifinity-v1'])]
    start=time.monotonic()
    try:rc=subprocess.run([*cmd,'--output='+str(E/'diagnostic-only.json')],stdout=f,stderr=f,timeout=58).returncode
    except subprocess.TimeoutExpired:rc='timeout'
    print('diagnostic, not counted',rc,round(time.monotonic()-start,4))
