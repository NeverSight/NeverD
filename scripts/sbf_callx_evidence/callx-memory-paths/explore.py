from entry import *
from sample import show,near
from initializers import ns
def run(n):
 im=Image(n); ptr=ns.roots(im); starts=sorted(im.starts); allsites={s for a,s in todo if a==n}
 selected={};count=Counter()
 for row in remaining:
    if row['sample']!=n:continue
    s=int(row['slot']);p=int(row['origin_slot'] or s)
    k=(row['reg'],row['dereference_offsets'],row['field_byte'])
    count[k]+=1
    if k in selected:continue
    selected[k]=(s,p)
 print(n,len(ptr),len(allsites),len(selected))
 for k,(s,p) in sorted(selected.items(),key=lambda x:(-count[x[0]],x[1]))[:26]:
    ancestors=near(im,[s],180,True)
    entries=sorted((w,x) for x,w in ancestors.items() if x in im.entries)
    lit=sorted((w,x) for x,w in ancestors.items() if x in ptr)
    print(k,count[k],p,s,'entries',entries[:3],'literals',lit[:3])
    if n=='saber':show(im,max(s-5,p),s+1)
for n in sys.argv[1:]:run(n)
