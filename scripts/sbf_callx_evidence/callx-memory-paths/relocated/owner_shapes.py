"""Group bound-only sites by the normalized code shape of their owner function.

Shape = opcode, registers and offsets of every instruction in the function with
call targets and LDDW immediates dropped; identical shapes across programs are
the same library function compiled the same way."""
import bisect, collections, hashlib, json, os, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
os.chdir(M); sys.path.insert(0, str(M))
import entry  # noqa: E402
census = json.load(open('relocated/out7/census-open-now.json'))['sites']
shape_sites = collections.defaultdict(list)
shape_info = {}
for name, ss in sorted(census.items()):
    im = entry.Image(name)
    cert = json.load(open('relocated/out7/%s.json' % name))
    starts = sorted({im.entry} | set(im.calls.values()) | set(cert['released_slots']) | set(im.functions.values()))
    for s, v in ss.items():
        f = v['owner']; i = bisect.bisect_right(starts, f)
        end = starts[i] if i < len(starts) else len(im.ins)
        h = hashlib.sha256()
        for pc in range(f, end):
            if pc not in im.starts: continue
            op, d, sr, off, imm = im.ins[pc]
            keep = imm if op not in (0x85, 0x18, 0x00) and im.op[op][1] not in ('Exit',) else 0
            h.update(b'%d,%d,%d,%d,%d;' % (op, d, sr, off, keep))
        key = h.hexdigest()[:16]
        shape_sites[key].append((name, int(s), f, int(s) - f, v['kind']))
        shape_info[key] = end - f
rank = sorted(shape_sites.items(), key=lambda kv: -len(kv[1]))
tot = sum(len(v) for v in shape_sites.values())
print('sites', tot, 'shapes', len(shape_sites))
acc = 0
for k, v in rank[:40]:
    acc += len(v)
    progs = len({x[0] for x in v}); rel = collections.Counter(x[3] for x in v).most_common(3)
    print(k, 'size', shape_info[k], 'sites', len(v), 'programs', progs, 'cum', acc, 'rel', rel, collections.Counter(x[4] for x in v).most_common(2), v[0][:3])
json.dump({k: v for k, v in rank}, open('relocated/out7/owner-shapes.json', 'w'))
