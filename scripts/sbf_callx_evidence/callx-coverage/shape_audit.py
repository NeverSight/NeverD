"""Extra controls: pin the caller frame to the valid v0/v3 stack lattice, and include endian and negation expressions."""
from signed import checked
from image import *
src=checked.replace(" def no(step,tag)", """ # Fixed VM profile; a caller frame is real but its call depth can remain unknown.
 assert im.v in (0,3)
 fp0=regs[10][1];stride=8192 if im.v==0 else 4096;bottom=(2<<32)+4096
 cond.extend([z3.UGE(fp0,bottom),z3.ULE(fp0,bottom+stride*63),((fp0-Num(bottom))&Num(stride-1))==0])
 def no(step,tag)""")
src=src.replace("     elif target==to:", """     elif target==to:
      cond.append(z3.ULE(fp0,Num(bottom+stride*(62-len(frames)))))""")
src=src.replace("    elif k=='Mov':","""    elif k=='Neg':
     a,x,dep=regs[d];regs[d]=((-a)&((1<<w)-1) if isinstance(a,int) else None,shrink(-x,w),dep)
    elif k in ('EndianBE','EndianLE') and i in (16,32,64):
     a,x,dep=regs[d]
     res=shrink(x,i) if k=='EndianLE' else z3.Concat(*[z3.Extract(8*q+7,8*q,x) for q in range(i//8)])
     if res.size()<64:res=z3.ZeroExt(64-res.size(),res)
     concrete=int.from_bytes((a&M).to_bytes(8,'little')[:i//8],'big' if k=='EndianBE' else 'little') if isinstance(a,int) else None
     regs[d]=(concrete,res,dep)
    elif k=='Mov':""")
ctx={};exec(compile(src,'layout-controls','exec'),ctx)
def run():
 rows=[]
 for n in sorted({r['sample'] for r in rd('independent-rechecks.json')['rows']}):
  im=Image(n)
  for d0 in ('static-walk','variants-frontier'):
   f=z/d0/(n+'.json')
   if not f.exists():continue
   for c in rd(f)['hits']:
    data=(z/c['trace']).read_bytes() if c.get('trace') else None
    pf=ctx['check'](im,c,data)
    ok=bool(pf and im.slot(pf['expression_result'])==c['target'])
    if not ok:print(n,c['site'],len(c['path']),flush=True)
    rows.append(dict(sample=n,site=c['site'],target=c['target'],mode=c['mode'],ok=ok))
 save('shape-checks.json',dict(source_sha256=sha(src.encode()),rows=rows))
 print(len(rows),sum(v['ok'] for v in rows))
if __name__=='__main__':run()
