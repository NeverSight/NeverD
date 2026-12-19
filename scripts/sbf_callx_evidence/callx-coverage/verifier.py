"""Independent bit-vector check of the projected route and all reaching scratch bytes."""
from image import *
import runpy,concurrent.futures
src=(p/'recheck-paths.py').read_text().split('def run(n):')[0]
src=src[:src.index("    r=c['register'];")]+'''    step=c['step'];row=struct.unpack_from('<12Q',trace,step*96);assert row[11]==pc0
    for r in c['registers']:regs[r]=(row[r],Num(row[r]),frozenset(['r'+str(r)]))
    for adr,value in c['prior_cells']:words[(adr,8)]=(value,Num(value),frozenset([adr]))
'''+src[src.index(' def no(step,tag)'):]
src=src.replace("if trace is not None and (not final[2] or not ('register' in final[2] or c['prior_cells'])):return None","if trace is not None and not final[2]:return None")
exec(compile(src,'bit_vector_checker','exec'))
def observe(im,data,step,adr):
 assert adr>>32 in (2,3) and im.v in (0,3)
 row=lambda k:struct.unpack_from('<12Q',data,96*k)
 calls=[]
 for j in range(step-1,-1,-1):
  r=row(j);pc=r[11];op,d,s,off,imm=im.ins[pc]
  mn,k,form,w,eff=im.op[op]
  if k=='Call' and pc not in im.calls:
   host=hosts.get(imm&0xffffffff)
   if host in (b'sol_memcpy_',b'sol_memmove_',b'sol_memset_'):lo,hi=r[1],r[1]+r[3]
   elif host==b'sol_memcmp_':lo,hi=r[4],r[4]+4
   elif host in (b'sol_log_',b'sol_log_64_',b'sol_log_data',b'sol_log_pubkey',b'sol_log_compute_units_'):lo,hi=0,0
   else:return
   if hi>=(1<<64) or (hi!=lo and lo<adr+8 and hi>adr):return
   calls.append([j,pc,host.decode(),lo,hi])
  elif k in ('Call','CallX','Exit'):
   fp=r[10] if k=='Exit' else row(j+1)[10]
   if fp<4096 or (fp-4096<adr+8 and fp>adr):return
  elif k in ('Store','Load'):
   b=(r[d if k=='Store' else s]+off)%(1<<64)
   if b<adr+8 and b+w//8>adr:
    if b!=adr or w!=64:return
    value=row(j+1)[d] if k=='Load' else (r[s] if form=='StoreReg' else imm%(1<<64))
    return dict(address=adr,value=value,step=j,slot=pc,operation=k,crossed=calls)
