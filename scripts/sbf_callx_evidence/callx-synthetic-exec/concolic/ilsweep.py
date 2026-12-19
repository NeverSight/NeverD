"""Instruction-data length sweep.

Borsh's try_from_slice fails with "Not all bytes read" when instruction data has
trailing bytes, and with "unexpected length of input" when it is cut short;
both build an io::Error with a custom payload that is converted, often by
formatting it (to_string), and dropped. The earlier sweeps changed account data
lengths (sweep.py) and instruction data byte values (valsweep.py), never the
instruction data length. For realized seeds (mainnet-derived first), the
instruction data is lengthened by 1 and by 8 zero bytes, and cut to its length
minus one, to 8 bytes, to 1 byte and to nothing. Only the instruction data and
its length change, so a realized seed stays realizable. Hits are recorded in
steer's result format for verify_hits.py (derived from valsweep.py).
Usage: ilsweep.py <out> [seeds-per-program] [programs...]"""
import collections, copy, hashlib, json, os, shutil, sys, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import steer  # noqa: E402

out = Path(sys.argv[1]).resolve()
per_program_seeds = int(sys.argv[2]) if len(sys.argv) > 2 else 12
names = sys.argv[3:] or [n for n in sorted(steer.PROGRAMS) if steer.open_sites(n)]
MAX_REPLAYS = int(os.environ.get('VS_REPLAYS', '3000'))
MAX_SECONDS = float(os.environ.get('VS_SECONDS', '1500'))


def mutations(data):
    out = [(data + b'\x00', 'instruction data lengthened by one zero byte'),
           (data + b'\x00' * 8, 'instruction data lengthened by eight zero bytes')]
    if len(data) > 0:
        out.append((data[:-1], 'instruction data cut by one byte'))
        out.append((b'', 'instruction data emptied'))
    if len(data) > 8:
        out.append((data[:8], 'instruction data cut to 8 bytes'))
    if len(data) > 1:
        out.append((data[:1], 'instruction data cut to 1 byte'))
    return out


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


def sweep(name):
    dest = out / name
    if (dest / 'result.json').exists():
        return name, json.loads((dest / 'result.json').read_text())['hits']
    dest.mkdir(parents=True, exist_ok=True)
    sites = steer.open_sites(name)
    hits, stats = {}, collections.Counter()
    start = time.time()
    done_blobs = set()
    for f, r in seeds_for(name):
        fx = json.loads(Path(f).read_text())
        data = bytes.fromhex(fx['data'])
        for mutated, why in mutations(data):
            if True:
                if stats['replays'] >= MAX_REPLAYS or time.time() - start > MAX_SECONDS:
                    continue
                w = copy.deepcopy(fx)
                w['data'] = mutated.hex()
                blob = json.dumps(dict(w, traces=None, new_pairs=None), sort_keys=True).encode()
                h = hashlib.sha256(blob).hexdigest()[:16]
                if h in done_blobs:
                    continue
                done_blobs.add(h)
                w['derived'] = dict(parent=str(f), changed=why)
                fp = dest / 'fixtures' / (h + '.json')
                fp.parent.mkdir(parents=True, exist_ok=True)
                fp.write_text(json.dumps(w, indent=1))
                res = steer.replay(name, fp, dest / 'runs' / h)
                stats['replays'] += 1
                if res is None:
                    stats['replay_failed'] += 1
                    fp.unlink()
                    shutil.rmtree(dest / 'runs' / h, ignore_errors=True)
                    continue
                hit = False
                for slot, target, step in res['pairs']:
                    if slot in sites and str(slot) not in hits:
                        hits[str(slot)] = dict(target=target, step=step, fixture=str(fp))
                        hit = True
                if not hit:
                    fp.unlink()
                    shutil.rmtree(dest / 'runs' / h, ignore_errors=True)
    doc = dict(program=name, open_sites=len(sites), hits=hits, stats=dict(stats), seconds=round(time.time() - start, 1))
    (dest / 'result.json').write_text(json.dumps(doc, indent=1) + '\n')
    return name, hits


if __name__ == '__main__':
    with ThreadPoolExecutor(int(os.environ.get('VS_JOBS', '3'))) as pool:
        for name, hits in pool.map(sweep, names):
            print(name, sorted(map(int, hits)), flush=True)
