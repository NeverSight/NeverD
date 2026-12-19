"""Write, per program, a bitmap of slots within the static backward radius of open sites."""
import csv, itertools, os, sys
from collections import defaultdict, deque
E = sys.argv[1]
os.chdir(E)
sys.path.insert(0, E)
import entry
out, names = sys.argv[2], sys.argv[3:]
rem = defaultdict(set)
for r in csv.DictReader(open('final/remaining.csv')):
    rem[r['sample']].add(int(r['slot']))
for n in names or sorted(rem):
    im = entry.Image(n)
    dist = dict.fromkeys(rem[n], 0)
    todo = deque(sorted(rem[n]))
    while todo:
        pc = todo.popleft()
        if dist[pc] >= 490:
            continue
        for pr in itertools.chain(im.pred.get(pc, ()), im.direct.get(pc, ())):
            if pr not in dist:
                dist[pr] = dist[pc] + 1
                todo.append(pr)
    bits = bytearray(len(im.ins))
    for pc in dist:
        bits[pc] = 1
    open(os.path.join(out, n + '.bin'), 'wb').write(bytes(bits))
    print(n, len(rem[n]), len(dist), flush=True)
