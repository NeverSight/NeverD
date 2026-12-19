"""The independent route checker in prefix mode: is a partial path feasible?

Same semantics as the screening checker; at the end of the given slots it only
solves the accumulated guards instead of requiring a CALLX with a target. A
path the checker cannot follow (an unadmitted access, an abort) is reported
infeasible, which is what screening would do with any extension of it."""
import re, sys
_argv = sys.argv
sys.argv = [sys.argv[0]]
from checking import extended   # noqa: E402
sys.argv = _argv
_src = extended
_m = re.search(r"\n( *)if j==len\(slots\):\n( *)if k!='CallX':return None", _src)
assert _m, 'end-of-path check not found'
_i1, _i2 = _m.group(1), _m.group(2)
_src = (_src[:_m.start()] + f"\n{_i1}if j==len(slots):\n{_i2}solver=z3.SolverFor('QF_BV');solver.set(timeout=2000);solver.add(*cond);return solver.check()!=z3.unsat"
        + _src[_m.end():])
_env = {}
exec(compile(_src, 'prefix-checker', 'exec'), _env)
_check = _env['check']
_cache = {}


def feasible(im, path):
    key = (im.n, tuple(path))
    r = _cache.get(key)
    if r is None:
        try:
            r = bool(_check(im, {'path': list(path), 'target': None}))
        except Exception:
            r = True          # never prune on a checker limitation
        if len(_cache) > 200000:
            _cache.clear()
        _cache[key] = r
    return r
