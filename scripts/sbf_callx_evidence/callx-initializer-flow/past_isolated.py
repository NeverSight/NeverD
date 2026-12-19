"""Separate process for the previous independent check that reported QF_BV timeout.
Same formula, solver, input and time allowance. Always re-run all native controls."""
from certification import *
import time
if __name__=='__main__':
    label='candidate'
    ident=release(label)
    pending='raydium-launchlab'
    target=D/'candidate-previous'/(pending+'.json')
    if not target.exists():
        chk=Image(pending)
        prior_review.V=D;prior_review.todo=todo
        row,c,_=next(item for item in prior_review.inspect_previous(Z,'final-rechecks',pending) if item[1]['site']==37758)
        assert len(c['path'])==286 and row['mode']=='static'
        start=time.monotonic();proof=original(chk,c,None)
        assert proof and chk.slot(proof['expression_result'])==c['target']
        print('isolated QF_BV',pending,c['site'],round(time.monotonic()-start,3),'s',row['path_hash'],flush=True)
        save(D/'independent-recheck.json',dict(sample=pending,slot=c['site'],sha256=fh(assets[pending]),proof=proof,checker=sha(va.checked.encode()),path_sha256=row['path_hash'],timeout_ms=5000))
        def same_query(im,req,data):
            if im.n==pending and req==c:
                assert data is None
                return proof
            return original(im,req,data)
        import certification
        certification.original=same_query
        previous_job((pending,target.parent,ident['worker_sha256']))
    past(label,ident['worker_sha256'])
    assert release(label)==ident
