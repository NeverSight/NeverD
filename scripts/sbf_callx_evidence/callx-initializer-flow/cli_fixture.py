"""Transient, synthetic legacy layout corresponding to the path replay test, not a corpus sample."""
from assertions import *
import struct,tempfile
worker=q/'build-callx/bin/neverd-sbf-corpus'
def fixture(op,offset):
    def word(op,regs=0,off=0,i=0):return struct.pack('<BBhI',op,regs,off,i)
    text=word(0x18,1,0,40)+word(0,0,0,1)+word(op,0x12,offset)+word(0x8d,0,0,2)*2+word(0x95)
    names=b'\0.text\0.data\0.shstrtab\0'
    off=64+len(text)
    start=(off+len(names)+7)&~7
    hdr=struct.pack('<16sHHIQQQIHHHHHH',b'\x7fELF\x02\x01\x01',3,247,1,0,0,start,0,64,56,0,64,4,3)
    def section(name,kind,flags,addr,offset,size,align):
        return struct.pack('<IIQQQQIIQQ',name,kind,flags,addr,offset,size,0,0,align,0)
    return (hdr+text+names).ljust(start+64,b'\0')+section(1,1,6,0,64,len(text),8)+section(7,1,0,len(text),off,0,8)+section(13,3,0,0,off,len(names),1)
logs=[]
with tempfile.TemporaryDirectory(dir=d) as td:
    for op,off,last,expected in [(0x1d,1,4,5),(0x1d,1,3,None),(0x5d,1,3,5),(0x5d,1,4,None),(0x1d,0,3,None)]:
        elf=Path(td)/'fixture.so'
        elf.write_bytes(fixture(op,off))
        for kind,scope in [('callx-path','conditional_on_instruction_path'),('callx-route','conditional_on_call_route')]:
            file=Path(td)/(str(len(logs))+'.json')
            args=['--loader=loader-v3','--cluster=mainnet-beta','--kind='+kind,'--path-slots=0,2,'+str(last),'--max-input-bytes=67108864','--max-output-bytes=536870912']
            p=subprocess.run([worker,elf,*args,'--output='+str(file)],capture_output=True,timeout=60)
            assert p.returncode==0,(p.stdout[-540:],p.stderr[-300:])
            data=rd(file);assert data['scope']==scope and data.get('target_slot')==expected,(op,off,last,data)
            logs.append(dict(kind=kind,opcode=op,offset=off,last=last,expected=expected,fixture=digest(elf),output=data))
print(len(logs),'synthetic conditional CLI cases passed')
dump(d/'cli-validation.json',dict(worker=digest(worker),tests=logs))
