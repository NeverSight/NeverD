"""seek_s plus symbolic store forwarding for unknown values.

Loading an unknown value from a known address (absolute or frame-relative)
gives it the shadow last stored there, or a shadow named by the address, so
two loads of one word compare as one value. Stores record the stored value's
shadow; every invalidation of the engine's memory drops overlapping entries.
The shadow memory flows through callees like the engine's memory."""
from seek_s import *  # noqa: F401,F403
import seek_s
SMEM = '''
def _key(a):
    return a if isinstance(a, int) else a[1]
def _sinval(sm, adr, w):
    if adr is None:
        return ()
    out = []
    for (a, size), sh in sm:
        if type(a) is type(adr):
            x, y = _key(a), _key(adr)
            if x < y + w and y < x + size:
                continue
        elif (isinstance(a, int) and 2 << 32 <= a < 3 << 32) or (isinstance(adr, int) and 2 << 32 <= adr < 3 << 32):
            continue
        out.append(((a, size), sh))
    return tuple(out)
def _sget(sm, adr, w):
    for (a, size), sh in sm:
        if a == adr and size == w:
            return sh
    return None
'''
src = SMEM + seek_s.script
src = src.replace("(list(first)+[(),(None,)*11]) if len(first)==11 else list(first)",
                  "(list(first)+[(),(None,)*11,(),0]) if len(first)==11 else list(first)")
old_load = """        regs[d]=memread(im,mem,adr,w//8)"""
assert src.count(old_load) == 1
src = src.replace(old_load, old_load + """
        _ld=None
        if regs[d] is None and adr is not None:
         _ld=_sget(regs[13],adr,w//8) or (('L',adr,w//8,regs[14]),0)
         if _sget(regs[13],adr,w//8) is None:regs[13]=regs[13]+(((adr,w//8),_ld),)""")
old_store = """        inval(mem,addr,width)"""
assert src.count(old_store) == 1
src = src.replace(old_store, old_store + """
        regs[13]=_sinval(regs[13],addr,width)
        if addr is not None and form=='StoreReg' and regs[s] is None:regs[13]=regs[13]+(((addr,width),regs[12][s] if regs[12][s] is not None else (('S',pc,addr,width),0)),)""")
old_upd = """        if regs[d] is not None:_nw=None
        elif k=='Mov' and form=='DstSrc' and w==64:"""
assert src.count(old_upd) == 1
src = src.replace(old_upd, """        if regs[d] is not None:_nw=None
        elif k=='Load' and _ld is not None:_nw=_ld
        elif k=='Mov' and form=='DstSrc' and w==64:""")
# _ld must exist for every instruction.
src = src.replace("\n       _pre=regs[12]", "\n       _pre=regs[12];_ld=None")
# Calls that clear memory clear the shadow memory as well.
old_clear = """        else:nextregs[:6]=[None]*6;nextmem.clear();"""
assert src.count(old_clear) == 1
src = src.replace(old_clear, """        else:nextregs[:6]=[None]*6;nextmem.clear();nextregs[13]=();nextregs[14]=pc;""")
for old in ["          else:nextmem.clear()",
            "         elif name not in (b'sol_log_',b'sol_log_64_',b'sol_log_compute_units_',b'sol_log_pubkey',b'sol_log_data'):nextmem.clear()"]:
    assert src.count(old) == 1, old
    src = src.replace(old, old + ";nextregs[13]=();nextregs[14]=pc")
old_copy = "           inval(nextmem,dest,nbytes)"
assert src.count(old_copy) == 1
src = src.replace(old_copy, old_copy + ";nextregs[13]=_sinval(nextregs[13],dest,nbytes)")
old_entry = "mm=mem.copy();inval(mm,plus(rr[10],-4096),4096)"
assert src.count(old_entry) == 1
src = src.replace(old_entry, old_entry + ";rr[13]=_sinval(rr[13],plus(rr[10],-4096),4096)")
old_exit = "         _r0sh=regs[12][0];resume,_,save=frames[-1];inval(mem,plus(regs[10],-4096),4096);regs[6:]=save;"
assert src.count(old_exit) == 1
src = src.replace(old_exit, "         _r0sh=regs[12][0];_sm=_sinval(regs[13],plus(regs[10],-4096),4096);resume,_,save=frames[-1];inval(mem,plus(regs[10],-4096),4096);regs[6:]=save;regs[13]=_sm;")
script = src
