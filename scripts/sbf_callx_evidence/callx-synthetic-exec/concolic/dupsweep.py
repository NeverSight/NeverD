"""Duplicate-account sweep.

For realized seeds, one writable, non-signing constructed account is listed
a second time in place of another such account (steer.Search.duplicated). A
transaction may name an account twice; the runtime then hands the program
two AccountInfos sharing one RefCell, so borrowing both mutably panics
("already borrowed") and the panic handler formats the error, and programs
that compare account keys take their duplicate-account paths. Hits are
recorded in steer's result format for verify_hits.py."""
import collections, copy, hashlib, json, sys, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import sbfsym  # noqa: E402
import steer  # noqa: E402

out = Path(sys.argv[1])
per_program_seeds = int(sys.argv[2]) if len(sys.argv) > 2 else 20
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
    searcher = steer.Search.__new__(steer.Search)
    for f, r in seeds_for(name):
        fx = json.loads(Path(f).read_text())
        for v in searcher.duplicated(fx, limit=6):
            blob = json.dumps(v, sort_keys=True).encode()
            h = hashlib.sha256(blob).hexdigest()[:16]
            x = next(i for i, a in enumerate(v['accounts']) if a.get('dup_of') is not None)
            v['derived'] = dict(parent=str(f), changed='account %d listed again as a duplicate of account %d' % (x, v['accounts'][x]['dup_of']))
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
                if slot in sites and str(slot) not in hits:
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
