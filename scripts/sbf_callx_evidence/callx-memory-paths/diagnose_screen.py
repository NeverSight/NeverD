"""Tabulate where the independent checker rejects a group's candidates."""
import collections, re, sys
sys.argv = [sys.argv[0]] + sys.argv[1:]
group = sys.argv[1]
from checking import *            # noqa: E402,F403  (builds `extended`)
src = extended
lines = src.split('\n')
fails = collections.Counter()
patched = []
for i, line in enumerate(lines):
    if re.search(r'\breturn None\b', line):
        line = line.replace('return None', f'return _fail({i})')
    patched.append(line)
env = {'_fail': None}
def _fail(i):
    fails[i] += 1
    return None
env['_fail'] = _fail
exec(compile('\n'.join(patched), 'diagnose', 'exec'), env)
check = env['check']
total = 0
for n in names:
    try:
        cs = list(proposals(n, [group]))
    except Exception:
        continue
    if not cs:
        continue
    im = Image(n)
    for g, c in cs[:40]:
        total += 1
        check(im, c)
print('candidates', total)
for i, k in fails.most_common(8):
    print(k, i, lines[i].strip()[:150])
