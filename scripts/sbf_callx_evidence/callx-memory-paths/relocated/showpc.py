"""Show code around a slot and the register values traces saw there."""
import collections, glob, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
os.chdir(M); sys.path.insert(0, str(M))
import entry  # noqa: E402
name, pc = sys.argv[1], int(sys.argv[2])
before = int(sys.argv[3]) if len(sys.argv) > 3 else 20
after = int(sys.argv[4]) if len(sys.argv) > 4 else 6
im = entry.Image(name)
for p in range(pc - before, pc + after):
    if p in im.starts:
        r = im.render(p)
        print(('>' if p == pc else ' '), r[0], r[1], 'd=%d s=%d off=%d imm=%s' % (r[2], r[3], r[4], r[5]), '->%s' % r[6] if r[6] is not None else '', im.after.get(p))
programs = {l.split('\t')[0]: l.split('\t')[2] for l in open(X / 'programs.tsv')}
seen = collections.Counter()
files = glob.glob(str(X / 'out' / name / '**' / '*.regs'), recursive=True) + glob.glob(str(M / 'traces' / name / '*.regs'))
for path in files:
    idp = path[:-5] + '.program_id'
    if not (os.path.exists(idp) and open(idp).read().strip() == programs[name]):
        continue
    data = Path(path).read_bytes()
    for o in range(0, len(data) - 95, 96):
        if struct.unpack_from('<Q', data, o + 88)[0] == pc:
            regs = struct.unpack_from('<11Q', data, o)
            op, d, s, off, imm = im.ins[pc]
            seen[(hex(regs[d]), hex(regs[s]))] += 1
print('trace files', len(files), 'values at pc (dst, src):', seen.most_common(8))
