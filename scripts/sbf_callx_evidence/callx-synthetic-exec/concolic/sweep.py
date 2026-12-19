"""Deserialization-failure sweep.

For realized seeds, every constructed account with data is replayed with its
data shortened to its first 8 bytes, shortened by one byte, and lengthened
by one zero byte. A program reading that account then fails deserialization
at that point (borsh "unexpected length of input" or "not all bytes read",
Anchor AccountDidNotDeserialize), which drops an io::Error carrying a custom
payload and logs the error: paths the generator rarely reaches. Only the
length of constructed accounts changes, which keeps a realized seed
realizable. Hits are recorded in steer's result format for verify_hits.py."""
import collections, copy, hashlib, json, sys, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import sbfsym  # noqa: E402
import steer  # noqa: E402

out = Path(sys.argv[1])
per_program_seeds = int(sys.argv[2]) if len(sys.argv) > 2 else 12
names = sys.argv[3:] or [n for n in sorted(steer.PROGRAMS) if steer.open_sites(n)]


def seeds_for(name):
    seeds = steer.realized_seeds(name)
    # Mainnet-derived seeds first: they run real paths furthest.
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
    for f, r in seeds_for(name):
        fx = json.loads(Path(f).read_text())
        for i, a in enumerate(fx['accounts']):
            if a['known'] or not a['data'] or a['executable']:
                continue
            n = len(a['data']) // 2
            for L in sorted({8, n - 1, n + 1} - {n}):
                if L < 0:
                    continue
                v = copy.deepcopy(fx)
                data = bytes.fromhex(a['data'])
                v['accounts'][i]['data'] = (data[:L] + bytes(max(0, L - len(data)))).hex()
                blob = json.dumps(v, sort_keys=True).encode()
                h = hashlib.sha256(blob).hexdigest()[:16]
                v['derived'] = dict(parent=str(f), changed='account %d data length %d -> %d' % (i, n, L))
                fp = dest / 'fixtures' / (h + '.json')
                if fp.exists():
                    continue
                fp.parent.mkdir(parents=True, exist_ok=True)
                fp.write_text(json.dumps(v, indent=1))
                res = steer.replay(name, fp, dest / 'runs' / h)
                stats['replays'] += 1
                if res is None:
                    stats['replay_failed'] += 1
                    continue
                hit = False
                for slot, target, step in res['pairs']:
                    if slot in sites and slot not in hits:
                        hits[str(slot)] = dict(target=target, step=step, fixture=str(fp))
                        hit = True
                if not hit:
                    import shutil
                    shutil.rmtree(dest / 'runs' / h, ignore_errors=True)
    doc = dict(program=name, open_sites=len(sites), hits=hits, stats=dict(stats), seconds=round(time.time() - start, 1))
    (dest / 'result.json').write_text(json.dumps(doc, indent=1) + '\n')
    return name, hits


with ThreadPoolExecutor(4) as pool:
    for name, hits in pool.map(sweep, names):
        print(name, sorted(map(int, hits)), flush=True)
