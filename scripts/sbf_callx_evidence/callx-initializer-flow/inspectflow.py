from initflow import *
def render(im,st,en,callback=None):
 for pc in range(st,en):
    if pc not in im.starts: continue
    op,d,s,off,i=im.ins[pc];mn,k,form,w,eff=im.op[op]
    if k=='Load':desc=f'r{d} = [r{s}{off:+}]'
    elif k=='Store':desc=f'[r{d}{off:+}] = '+(f'r{s}' if form=='StoreReg' else str(i))
    elif form=='LDDW':
       v=(im.ins[pc+1][4]<<32)|(i&0xffffffff)
       desc=f'r{d} = {v:#x} '+str(im.slot(v) or [(j,t) for j in (0,8,16,24,32,40) if (x:=im.ro(v+j,8)) and (t:=im.slot(x)) is not None] or '')
    elif k=='Call':desc=str(im.calls.get(pc) or image.hosts.get(i&0xffffffff))
    elif k=='CallX':desc=f'r{d if im.v==3 else i}'
    elif k=='Exit':desc=''
    elif k=='Jump':desc=str(pc+off+1)
    elif form.startswith('Branch'):desc=f'r{d},'+(f'r{s}' if form=='BranchReg' else str(i))+f' -> {pc+off+1}'
    else:desc=f'r{d},'+(f'r{s}' if form=='DstSrc' else str(i))
    print(f'{pc:6} {mn:8} {desc}',callback(pc) if callback else '')
if __name__=='__main__':
 n=sys.argv[1];im=Image(n)
 for a in sys.argv[2:]:
    if a=='summary':
        for k in sorted(todo):
            if k[0]!=n: continue
            r=ledger[k];s=k[1];a=r['origin_audit'];rc=a.get('receiver',{})
            print(s,'+' if k in both else '-',r.get('conditional_object_path',{}).get('premise','-'),a.get('field_offset'),'r'+str(rc.get('reg')), ','.join(str(i[2]) for i in rc.get('chain',[])),rc.get('pc'),len(rc.get('direct_callers',[])),rc.get('stop'))
    else:
        v,w=a.split(':');render(im,int(v),int(w))
