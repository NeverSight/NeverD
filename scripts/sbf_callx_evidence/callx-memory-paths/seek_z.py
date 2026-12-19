"""seek_m plus z3 pruning: at a branch on unknown data near a goal, keep a
successor only if the independent checker finds the path prefix feasible."""
from seek_m import *  # noqa: F401,F403
import seek_m
src = "import checking_prefix as _cp\nZ3_NEAR = 60\nZ3_CAP = 200\n" + seek_m.script
old = """         if _track and (k in ('Eq','Ne') or _sd[1]==0):"""
assert src.count(old) == 1
src = src.replace(old, """         if take is None and dist.get(vertex,99999)<Z3_NEAR and hit['z3_checks']<Z3_CAP*(1+hit['roots_seen']) and (hit.__setitem__('z3_checks',hit['z3_checks']+1) or True) and not _cp.feasible(im,(*prefix,*run,vertex)):
          hit['z3_pruned']+=1;continue
""" + old)
script = src
