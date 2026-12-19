from checking import *
import time
if __name__=='__main__':
    group='guided';out=D/(group+'-ok');out.mkdir(exist_ok=True)
    pending=set(names[:54])
    with ProcessPoolExecutor(2) as pool:
        while pending and len(list((D/group).glob('*.json')))<59:
            jobs=[n for n in sorted(pending) if (D/group/(n+'.json')).exists()][:2]
            if jobs:
                list(pool.map(screen,[(n,[group],out) for n in jobs]))
                pending-=set(jobs)
            else:time.sleep(8)
    print('completed early screening',54-len(pending),flush=True)
