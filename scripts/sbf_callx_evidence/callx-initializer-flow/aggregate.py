from initflow import *
from continuations import origins
from tagged import priority,tagged
from chains import ns
for n in sys.argv[1:]:
 im=Image(n)
 left={s for x,s in todo if x==n}
 assignments=defaultdict(list)
 for seq,target in origins(n):
    slots=[p for p in seq if im.ins[p][0]==0x8d]
    assignments[seq[0]].append((seq[-1],target,len(seq),len(slots)))
 goals={s for s in left if tagged((n,s))}
 dist=ns.distances(im,left,1000)
 print(n,len(left),len(goals),len(assignments))
 print('roots',[(p,dist.get(p),g[:3]) for p,g in list(assignments.items())[:11]])
 lits=[(pc, v) for pc,v in ns.roots(im).items() if pc in dist]
 print('lits',len(lits), Counter((im.slot(v)!=None,im.slot(v) in dist, any(im.slot(im.ro(v+j,8) or 0) in dist for j in (0,24,32,40))) for pc,v in lits))
 print('tags',len(priority(im,goals)),[(p,ledger[n,p]['origin_audit'].get('field_offset'),ledger[n,p]['origin_audit'].get('receiver',{}).get('pc'),len(im.direct.get(ledger[n,p]['origin_audit'].get('receiver',{}).get('pc'),()))) for p in sorted(left) if p in goals][:12])
 print('prefixes',[(r['candidate']['root'],r['candidate']['prior_end'],r['candidate']['site'],len(r['candidate']['path'])) for r in rd(D/'screened'/(n+'.json'))['matches']][:4])
