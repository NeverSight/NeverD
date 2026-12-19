from certification import *
import time
checked=va.checked
s=checked.replace('if answer!=z3.sat:return None', '''if answer!=z3.sat:
        print('non-sat',im.n,c['site'],answer,solver.reason_unknown(),flush=True)
        return None''')
diag=compile_checker(s)
ns=sorted({p.stem for folder,sub,tag in history for p in (folder/sub).glob('*.json') if p.stem!='index' and not (D/'candidate-previous'/p.name).exists()})
prior_review.V=D; prior_review.todo=todo
print(ns,flush=True)
for n in ns:
    im=Image(n);count=0
    for folder,sub,tag in history:
        if not (folder/sub/(n+'.json')).exists():continue
        for row,c,requests in prior_review.inspect_previous(folder,sub,n):
            data=(D/c['trace']).read_bytes() if c['mode']=='projection' else None
            begin=time.monotonic()
            r=diag(im,c,data);count+=1
            if not r or im.slot(r['expression_result'])!=c['target'] or time.monotonic()-begin>1.0:
                print(n,c['site'],tag,len(c['path']),row['mode'],round(time.monotonic()-begin,2),bool(r),flush=True)
    print(n,'checked',count,flush=True)
