"""Invalid-value sweep of constructed account data.

A Custom io::Error (boxed payload) is built when a deserializer meets a value
outside its type's range: borsh's invalid bool, Option tag or enum variant
index. Anchor maps a failed account deserialization to its own error code
and drops the io::Error, which for a Custom payload calls the payload's drop
through its vtable: 143 bound-only sites in 43 programs have that shape. A
truncated account (sweep.py) yields the static "unexpected length" message
instead, which skips the drop.

For each realized seed this reads its trace, finds byte loads from the data
of accounts the fixture constructs that are compared with a small constant
within the next few instructions (bool, Option and enum checks), and replays
the seed with that byte set to the constant, the constant plus one, 2 and
0xff. Only constructed account data changes, so a realized seed stays
realizable. Hits are recorded in steer's result format for verify_hits.py.
Usage: acctsweep.py <out> [seeds-per-program] [programs...]"""
import collections, copy, hashlib, json, os, shutil, sys, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import sbfsym  # noqa: E402
import steer  # noqa: E402

out = Path(sys.argv[1]).resolve()
per_program_seeds = int(sys.argv[2]) if len(sys.argv) > 2 else 12
names = sys.argv[3:] or [n for n in sorted(steer.PROGRAMS) if steer.open_sites(n)]
MAX_REPLAYS = int(os.environ.get('AS_REPLAYS', '3000'))
MAX_SECONDS = float(os.environ.get('AS_SECONDS', '1500'))
INPUT = 0x400000000


def seeds_for(name):
    seeds = steer.realized_seeds(name)
    seeds.sort(key=lambda fr: (0 if 'seeds-mainnet' in str(fr[0]) else 1, str(fr[0])))
    picked, seen = [], set()
    for f, r in seeds:
        if f in seen:
            continue
        seen.add(f)
        picked.append((f, r))
        if len(picked) >= per_program_seeds:
            break
    return picked


def checked_bytes(im, fx, pid, regs_path):
    """(account index, data offset) -> set of small constants the byte is compared with."""
    R = sbfsym.load_trace(regs_path)
    rows = R.tolist()
    loads = {}
    for k in range(len(rows) - 1):
        pc = rows[k][11]
        if pc not in im.starts:
            continue
        op, d, s, off, imm = im.ins[pc]
        if op == 0x79:
            a = (rows[k][s] + off) & ((1 << 64) - 1)
            if a >> 32 == 4:
                loads[a] = rows[k + 1][d]
    lay = sbfsym.Layout(fx, pid, loads)
    found = collections.defaultdict(set)
    for k in range(len(rows) - 1):
        pc = rows[k][11]
        if pc not in im.starts:
            continue
        op, d, s, off, imm = im.ins[pc]
        if op != 0x71:                       # ldxb
            continue
        a = (rows[k][s] + off) & ((1 << 64) - 1)
        sym = lay.symbolic.get(a)
        if not sym or sym[1] != 'account':
            continue
        reg = d
        for j in range(k + 1, min(k + 8, len(rows))):
            q = rows[j][11]
            if q not in im.starts:
                break
            o2, d2, s2, off2, imm2 = im.ins[q]
            name2, kind2, form2, w2, eff2 = im.op[o2]
            if form2 == 'BranchImm' and d2 == reg and 0 <= imm2 <= 255:
                found[(sym[2], sym[3])].add(imm2)
                break
            if kind2 == 'Mov' and form2 == 'DstSrc' and s2 == reg:
                reg = d2
                continue
            if kind2 == 'And' and form2 == 'DstImm' and d2 == reg:
                continue
            if d2 == reg and kind2 not in ('Store',) and form2 not in ('BranchImm', 'BranchReg'):
                break
    return found


def sweep(name):
    dest = out / name
    if (dest / 'result.json').exists():
        return name, json.loads((dest / 'result.json').read_text())['hits']
    dest.mkdir(parents=True, exist_ok=True)
    sites = steer.open_sites(name)
    pid = steer.PROGRAMS[name][2]
    im = sbfsym.entry.Image(name)
    hits, stats = {}, collections.Counter()
    start = time.time()
    done = set()
    for f, r in seeds_for(name):
        if stats['replays'] >= MAX_REPLAYS or time.time() - start > MAX_SECONDS:
            break
        fx = json.loads(Path(f).read_text())
        try:
            found = checked_bytes(im, fx, pid, r)
        except Exception as e:                 # a trace the layout does not fit
            stats['layout_error'] += 1
            continue
        stats['checked_bytes'] += len(found)
        for (i, o), consts in sorted(found.items()):
            data = bytes.fromhex(fx['accounts'][i]['data'])
            if o >= len(data):
                continue
            for v in sorted({c for c in consts} | {(c + 1) & 0xff for c in consts} | {2, 0xff}):
                if v == data[o] or stats['replays'] >= MAX_REPLAYS or time.time() - start > MAX_SECONDS:
                    continue
                w = copy.deepcopy(fx)
                w['accounts'][i]['data'] = (data[:o] + bytes([v]) + data[o + 1:]).hex()
                blob = json.dumps(dict(w, traces=None, new_pairs=None), sort_keys=True).encode()
                h = hashlib.sha256(blob).hexdigest()[:16]
                if h in done:
                    continue
                done.add(h)
                w['derived'] = dict(parent=str(f), changed='account %d data byte %d %02x -> %02x' % (i, o, data[o], v))
                fp = dest / 'fixtures' / (h + '.json')
                fp.parent.mkdir(parents=True, exist_ok=True)
                fp.write_text(json.dumps(w, indent=1))
                res = steer.replay(name, fp, dest / 'runs' / h)
                stats['replays'] += 1
                hit = False
                if res is not None:
                    for slot, target, step in res['pairs']:
                        if slot in sites and str(slot) not in hits:
                            hits[str(slot)] = dict(target=target, step=step, fixture=str(fp))
                            hit = True
                else:
                    stats['replay_failed'] += 1
                if not hit:
                    fp.unlink()
                    shutil.rmtree(dest / 'runs' / h, ignore_errors=True)
    doc = dict(program=name, open_sites=len(sites), hits=hits, stats=dict(stats), seconds=round(time.time() - start, 1))
    (dest / 'result.json').write_text(json.dumps(doc, indent=1) + '\n')
    return name, hits


if __name__ == '__main__':
    with ThreadPoolExecutor(int(os.environ.get('AS_JOBS', '3'))) as pool:
        for name, hits in pool.map(sweep, names):
            print(name, sorted(map(int, hits)), flush=True)
