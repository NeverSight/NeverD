"""Unsat cores of rejected route candidates: which constraints contradict."""
import collections, json, re, sys
group = sys.argv[1]
limit = int(sys.argv[2]) if len(sys.argv) > 2 else 300
sys.argv = [sys.argv[0]]
from checking import *            # noqa: E402,F403
src = extended
init = re.search(r'\bcond=\[\]', src)
assert init, 'no cond init'
src = src[:init.end()] + ';meta=[]' + src[init.end():]
src = src.replace("cond.extend([z3.UGE(fp0,bottom),z3.ULE(fp0,bottom+stride*63),((fp0-Num(bottom))&Num(stride-1))==0])",
                  "cond.extend([z3.UGE(fp0,bottom),z3.ULE(fp0,bottom+stride*63),((fp0-Num(bottom))&Num(stride-1))==0]);meta.extend([('frame',)]*3)")
src = src.replace("cond.append(z3.ULE(fp0,Num(bottom+stride*(62-len(frames)))))",
                  "cond.append(z3.ULE(fp0,Num(bottom+stride*(62-len(frames)))));meta.append(('depth',))")
src = src.replace("guard=pred(k,w,regs[d][1],regs[s][1] if f=='BranchReg' else Num(i&M));cond.append(guard if to!=nxt else z3.Not(guard))",
                  "guard=pred(k,w,regs[d][1],regs[s][1] if f=='BranchReg' else Num(i&M));cond.append(guard if to!=nxt else z3.Not(guard));meta.append(('branch',k,w,f,idx,pc,regs[d][0] is None,(regs[s][0] is None) if f=='BranchReg' else False))")
src = src.replace("left=shrink(x,w);right=shrink(y,w);cond.append(right!=0)",
                  "left=shrink(x,w);right=shrink(y,w);cond.append(right!=0);meta.append(('divisor',))")
m = re.search(r'\n( *)if answer!=z3\.sat:return None', src)
ind = m.group(1)
block = (f"\n{ind}if answer!=z3.sat:\n"
         f"{ind} s2=z3.SolverFor('QF_BV');s2.set(timeout=8000);tr=[z3.Bool('k%d'%q) for q in range(len(cond))]\n"
         f"{ind} for t0,c0 in zip(tr,cond):s2.assert_and_track(c0,t0)\n"
         f"{ind} if s2.check()==z3.unsat:\n"
         f"{ind}  core={{str(x) for x in s2.unsat_core()}};CORES.append([meta[q] for q in range(len(cond)) if 'k%d'%q in core])\n"
         f"{ind} else:CORES.append(['unknown'])\n"
         f"{ind} return None")
src = src[:m.start()] + block + src[m.end():]
assert 'CORES.append' in src and ';meta=[]' in src
env = {'CORES': []}
exec(compile(src, 'cores', 'exec'), env)
check = env['check']
done = 0
for n in names:
    try:
        cs = list(proposals(n, [group]))
    except Exception:
        continue
    if not cs:
        continue
    im = Image(n)
    for g, c in cs[:25]:
        check(im, c)
        done += 1
    if done >= limit:
        break
cores = env['CORES']
print('candidates', done, 'unsat cores', len(cores))
sizes = collections.Counter(min(len(c), 6) for c in cores)
print('core sizes (6 = 6+)', dict(sorted(sizes.items())))
kinds = collections.Counter()
for c in cores:
    sig = tuple(sorted({(m[0],) + ((m[1], m[2], m[3]) if m[0] == 'branch' else ()) for m in c if m != 'unknown'}))
    kinds[sig] += 1
for sig, k in kinds.most_common(12):
    print(k, sig)
