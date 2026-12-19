from pathlib import Path
from collections import *
import json,struct
patterns=Counter();foot=Counter()
def read(p):return json.loads(p.read_bytes())
for p in sorted(Path('numeric-ok').glob('*.json')):
 r=read(p)
 img=Path('images')/p.stem
 if not r['matches']:continue
 raw=img.read_bytes()
 def word(x):return struct.unpack_from('<BBhi',raw,32+8*x)
 roots={};full=read(Path('numeric')/p.name)
 for row in r['matches']:
    c=row['candidate']
    if c['source']!='numeric_2':continue
    root=c['root'];path=c['path']
    start=next((j for j,x in enumerate(path) if x in full['roots']),-1)
    call=next((j for j,x in enumerate(path) if word(x)[0] in (0x85,0x8d)),-1)
    head=bytes(word(x)[0] for x in path[:min(12,call+1)]).hex()
    roots[root]=(head,call,start,len(path))
    patterns[head]+=1;foot[(call,start)]+=1
 if roots: print(p.stem,len(roots),list(roots.items())[:3])
print(patterns.most_common(8),foot.most_common(8))
