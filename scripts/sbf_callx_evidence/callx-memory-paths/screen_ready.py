from checking import *
import time
if __name__=='__main__':
 group=sys.argv[1];out=D/(group+'-ok');out.mkdir(exist_ok=True)
 expected=set(names);jobs=sorted([f.stem for f in (D/group).glob('*.json')])
 with ProcessPoolExecutor(2) as pool:
    while expected:
        jobs=[f.stem for f in (D/group).glob('*.json') if f.stem in expected]
        if jobs:
            jobs.sort()
            list(pool.map(screen,[(n,[group],out) for n in jobs]))
            expected-=set(jobs)
        else:time.sleep(6)
 print('verified',len(names),flush=True)
