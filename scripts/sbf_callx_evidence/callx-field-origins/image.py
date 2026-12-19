from common import *
import re,bisect
table=re.findall(r'^SBF_OPCODE\((\w+), (0x\w+), "([^"]+)", (\w+), (\w+), (\d+), (\w+), (\w+)\)',(q/'include/neverd/sbf/runtime/SBFOpcodes.def').read_text(),re.M)
def key(s):
    def rot(n,k):n&=0xffffffff;return ((n<<k)|(n>>(32-k)))&0xffffffff
    off=len(s)&~3
    h=0
    for pos in range(0,off,4):
        w=int.from_bytes(s[pos:pos+4],'little')
        h ^= (rot(w*0xcc9e2d51,15)*0x1b873593)&0xffffffff
        h=(rot(h,13)*5+0xe6546b64)&0xffffffff
    h ^= (rot(int.from_bytes(s[off:],'little')*0xcc9e2d51,15)*0x1b873593)&0xffffffff
    h ^= len(s);h=((h^(h>>16))*0x85ebca6b)&0xffffffff;h=((h^(h>>13))*0xc2b2ae35)&0xffffffff
    return h^(h>>16)
catalog=(q/'include/neverd/sbf/runtime/SBFSyscalls.def').read_bytes()
names=re.findall(rb'^SBF_SYSCALL\(\w+,\s*"([^"]+)"',catalog,flags=re.M)
assert len(names)==len(re.findall(rb'^SBF_SYSCALL\(',catalog,flags=re.M))
hosts={key(n):n for n in names}
class Image:
 def __init__(self,n):
    self.n=n;raw=(z/'images'/n).read_bytes();assert sha(raw)==canon[n]['capture']
    self.v,self.base,self.entry,tlen=struct.unpack_from('<4Q',raw)
    self.text=raw[32:32+tlen];assert sha(self.text)==canon[n]['text']
    end=32+tlen;count=struct.unpack_from('<Q',raw,end)[0];end+=8
    self.functions=dict(struct.iter_unpack('<QQ',raw[end:end+count*16]));end+=count*16
    if self.v==0:assert not self.functions.keys()&hosts.keys()
    self.regions=[];count=struct.unpack_from('<Q',raw,end)[0];end+=8
    for _ in range(count):
      adr,immutable,length=struct.unpack_from('<3Q',raw,end);end+=24
      self.regions.append((adr,adr+length,immutable,raw[end:end+length]));end+=length
    assert end==len(raw)
    self.op={int(op,16):(name,k,f,int(w),eff) for _,op,name,k,f,w,v,eff in table if v in (('All','NotV2','V3Plus') if self.v==3 else ('All','NotV2','Legacy','V0Only','V0V1','V0Plus'))}
    self.ins=[(op,rs&15,rs>>4,off,imm) for op,rs,off,imm in struct.iter_unpack('<BBhi',self.text)]
    self.starts=set();self.calls={};self.after={};self.pred=defaultdict(list);self.direct=defaultdict(list);self.boundary={0,self.entry,*self.functions.values()}
    at=0
    while at<len(self.ins):
      self.starts.add(at);op,d,s,off,imm=self.ins[at];mnem,kind,form,w,eff=self.op[op];nxt=at+1+(form=='LDDW')
      if op==0x85:
       target=at+1+imm if self.v==3 and s==1 else self.functions.get(imm&0xffffffff) if self.v==0 else None
       if target is not None:self.calls[at]=target;self.direct[target].append(at);self.boundary.add(target)
      self.after[at]=([at+1+off] if kind=='Jump' else [] if kind=='Exit' else [nxt,at+1+off] if form in ('BranchImm','BranchReg') else [nxt])
      if form in ('BranchImm','BranchReg','Branch') or kind in ('Call','CallX','Exit','Jump'):
       self.boundary.add(nxt)
       if form in ('BranchImm','BranchReg','Branch'):self.boundary.add(at+1+off)
      at=nxt
    for pc,vec in self.after.items():
      for v in vec:
       if v in self.starts:self.pred[v].append(pc)
    self.entries={self.entry,*self.calls.values(),*self.functions.values()}
    self.blocks=sorted(self.boundary&self.starts)
 def byteoffset(self,addr,width):
    return (addr-self.base)//8 if self.base<=addr<self.base+len(self.text) and width>=0 else None
 def ro(self,addr,width):
    for a,b,valid,buf in self.regions:
      if valid and a<=addr and addr+width<=b:return int.from_bytes(buf[addr-a:addr-a+width],'little')
    return None
 def slot(self,val):
    at=((val-self.base)%(1<<64))//8
    return at if at in self.starts else None
 def block(self,pc):return self.blocks[bisect.bisect_right(self.blocks,pc)-1]
 def render(self,pc):
    op,d,s,off,imm=self.ins[pc];name=self.op.get(op,('?',))[0]
    return (pc,name,d,s,off,hex(imm&0xffffffff) if op in (0x18,0x85) else imm,self.calls.get(pc))
if __name__=='__main__':
 im=Image(sys.argv[1]);pos=list(map(int,sys.argv[2:]))
 print('image',im.v,hex(im.base),im.entry,[(hex(a),b-a,ok) for a,b,ok,_ in im.regions],len(im.direct),len(im.entries))
 for at in pos:
    print('---',at)
    print('nearest guest callees',sorted(e for e in im.entries if e<=at)[-3:])
    for pc in sorted(im.starts&set(range(at-13,at+6))):print(im.render(pc))
