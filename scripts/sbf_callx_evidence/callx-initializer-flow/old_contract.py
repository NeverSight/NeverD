from certification import *
import time, z3
name='raydium-launchlab'
def inspect():
    im=Image(name)
    prior_review.V=D;prior_review.todo=todo
    items=prior_review.inspect_previous(Z,'final-rechecks',name)
    row,c,requests=next(item for item in items if item[1]['site']==37758)
    assert len(c['path'])==286 and row['mode']=='static'
    start=time.monotonic();ret=original(im,c,None)
    print('fresh context raw replay',bool(ret),time.monotonic()-start,flush=True)
    if ret:
        assert im.slot(ret['expression_result'])==c['target']
        return
    # Canonicalize individual formulae without deleting or changing any branch condition.
    s=va.checked.replace('solver.add(*cond);answer=solver.check()',"""solver.add(*[z3.simplify(x) for x in cond]);answer=solver.check()
     print('simplified',len(cond),answer,solver.reason_unknown(),flush=True)""")
    assert 'timeout=5000' in s and s!=va.checked
    result=compile_checker(s)(im,c,None)
    print('simplified input',bool(result),flush=True)
    if result:assert im.slot(result['expression_result'])==c['target']
if __name__=='__main__':inspect()
