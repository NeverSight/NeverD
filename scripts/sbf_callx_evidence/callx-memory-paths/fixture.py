from pathlib import Path
import sys,subprocess,struct,tempfile,hashlib,json,os
d=Path(__file__).resolve().parent
def sha(b):return hashlib.sha256(b).hexdigest()
def word(op,regs=0,offset=0,imm=0):return struct.pack('<BBhI',op,regs,offset,imm&0xffffffff)
def sample(count,kill,kind):
    # All addresses are immutable image PCs or stack coordinates of this synthetic test.
    begin=[word(0x18,1),word(0,0,0,1),word(0x7b,0x1a,-2048)]
    body=[word(0x7a,10,-8*j,j) for j in range(count,0,-1)]
    extra={'none':[], 'last_byte':[word(0x72,10,-2041,0)],'adjacent':[word(0x72,10,-2040,1)],'unknown':[word(0x7b,0x13,0)],'omit':[word(0x7b,0x3a,-2048)]}[kill]
    tail=[word(0x79,0xa2,-2048)]
    if kind=='table':tail+=[word(0x79,0x22)]
    tail+=[word(0x8d,0,0,2),word(0x95)]
    code=begin+body+extra+tail
    exitpc=len(code)-1
    code[0]=word(0x18,1,0,(exitpc+(kind=='table'))*8)
    text=b''.join(code)
    data=struct.pack('<Q',(1<<32)+8*exitpc)
    names=b'\0.text\0.rodata\0.shstrtab\0'
    off=64+len(text)+len(data)
    start=(off+len(names)+7)&~7
    hdr=struct.pack('<16sHHIQQQIHHHHHH',b'\x7fELF\x02\x01\x01',3,247,1,0,0,start,0,64,56,0,64,4,3)
    def section(name,kind,flags,addr,offset,size,align):
        return struct.pack('<IIQQQQIIQQ',name,kind,flags,addr,offset,size,0,0,align,0)
    binary=(hdr+text+data+names).ljust(start+64,b'\0')+section(1,1,6,0,64,len(text),8)+section(7,1,2,len(text),64+len(text),8,8)+section(15,3,0,0,off,len(names),1)
    return binary,[0,*range(2,exitpc)],exitpc
def go(worker):
 logs=[]
 with tempfile.TemporaryDirectory(dir=d) as t:
    elf=Path(t)/'fixture.so'
    for kind in ['direct','table']:
     for count,kills in [(0,['none']),(127,['none']),(128,['none','adjacent','unknown','last_byte','omit']),(144,['none','unknown','last_byte'])]:
      for kill in kills:
        b,slots,goal=sample(count,kill,kind)
        elf.write_bytes(b);file=elf.with_suffix('.json')
        if file.exists():file.unlink()
        args=['--loader=loader-v3','--cluster=mainnet-beta','--kind=callx-route','--path-slots='+','.join(map(str,slots)),'--max-input-bytes=67108864','--max-output-bytes=536870912']
        p=subprocess.run([worker,elf,*args,'--output='+str(file)],capture_output=True,timeout=60)
        assert p.returncode==0,(p.stdout[-480:],p.stderr[-180:])
        data=json.loads(file.read_bytes())
        assert data['scope']=='conditional_on_call_route' and data['path_slots']==slots
        expected=goal if kill in ['none','adjacent'] else None
        actual=data.get('target_slot')
        logs.append(dict(kind=kind,count=count,control=kill,expected=expected,actual=actual,passed=actual==expected,input=sha(b),result=sha(file.read_bytes())))
        print(kind,count,kill,expected,actual,flush=True)
 return logs
if __name__=='__main__':
 w=Path(sys.argv[1])
 logs=go(w)
 (d/(sys.argv[2]+'.json')).write_text(json.dumps(dict(worker=sha(w.read_bytes()),tests=logs),indent=2)+'\n')
 print('passed',sum(r['passed'] for r in logs),'/',len(logs))
