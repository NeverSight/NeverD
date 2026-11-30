"""Retain both independent compiler builds and compare all bytes with scalar and batched copies."""
from pathlib import Path
from tempfile import TemporaryDirectory
from collections import Counter
import hashlib
import json
import platform
import subprocess as sp

here=Path(__file__).resolve().parent
out=Path("observations").resolve()
out.mkdir(exist_ok=True)
def sha(data):return hashlib.sha256(data).hexdigest()
def run(*args):return sp.check_output(list(map(str,args)))
def expected(width,gap,back,count,align,batch):
    buf=bytearray((i*37+11)&255 for i in range(256))
    step=-width if back else width
    src=128+align;dst=src+gap
    while count:
        n=min(batch,count)
        chunk=[buf[src+i*step:src+i*step+width] for i in range(n)]
        for i,value in enumerate(chunk):
            start=dst+i*step
            buf[start:start+width]=value
        src+=step*n;dst+=step*n;count-=n
    return bytes(buf)
cpu={r["field"]:r["data"] for r in json.loads(run("lscpu","-J"))["lscpu"]}
meta=dict(cpu={k:cpu.get(k) for k in ["Vendor ID:","Model name:","CPU family:","Model:","Hypervisor vendor:"]},
          kernel=platform.release(),source=sha((here/"copy.c").read_bytes()),tests={})
outputs=[]
with TemporaryDirectory() as temp:
    for compiler in ("gcc","clang"):
        exe=Path(temp)/compiler
        run(compiler,"-m32","-std=c11","-O2","-Wall","-Wextra","-Werror",here/"copy.c","-o",exe)
        raw=run(exe)
        assert run(exe)==raw
        (out/(compiler+".txt")).write_bytes(raw)
        outputs.append(raw)
        matched=Counter();differences=[]
        for line in raw.splitlines():
            *fields,hexdata=line.split()
            addr,width,gap,back,count,align,split=map(int,fields)
            buf=bytes.fromhex(hexdata.decode())
            assert len(buf)==256
            candidates=[n for n in range(1,count+1) if buf==expected(width,gap,back,count,align,n)]
            if split:assert 1 in candidates
            if 1 not in candidates:
                differences.append([addr,width,gap,back,count,align,split,candidates])
            matched[(addr,split,1 in candidates)]+=1
        assert sum(matched.values())==1440
        meta["tests"][compiler]=dict(raw=sha(raw),binary=sha(exe.read_bytes()),observations=sum(matched.values()),
                                     count_per_condition={str(k):v for k,v in matched.items()},different=differences)
        print(compiler,meta["cpu"],len(differences),flush=True)
assert outputs[0]==outputs[1]
(out/"results.json").write_text(json.dumps(meta,indent=2)+"\n")
