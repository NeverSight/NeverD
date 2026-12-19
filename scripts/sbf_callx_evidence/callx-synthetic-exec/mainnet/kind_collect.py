"""Mainnet fixtures for instruction kinds the existing seeds lack (public chain data only).

Like chain.py, but the transactions come from the signature history of given public addresses
(for example an Anchor pool's LP mint, whose history is mostly the liquidity instructions) and
only instructions whose 8-byte discriminator is in the wanted set are kept. Fixtures are built by
chain.fixtures (current account state via getMultipleAccounts). Requests name only public
program and account addresses and transaction signatures; nothing is submitted.
Usage: kind_collect.py <out dir> <program> (--addr A ... | --addr-file F) --kinds hex8,hex8 [--fetch N] [--sig-limit K]"""
import argparse, collections, hashlib, json, sys
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import chain  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument('out')
ap.add_argument('name')
ap.add_argument('--addr', action='append', default=[])
ap.add_argument('--addr-file', help='file with one public address per line')
ap.add_argument('--sig-limit', type=int, default=1000, help='signatures read per address')
ap.add_argument('--kinds', required=True)
ap.add_argument('--fetch', type=int, default=120)
ap.add_argument('--per-kind', type=int, default=6)
a = ap.parse_args()
_, fname, pid, loader, sha = chain.PROGRAMS[a.name]
want = set(a.kinds.split(','))
if a.addr_file:
    a.addr += [l.strip() for l in open(a.addr_file) if l.strip()]
sigs, seen_sig = [], set()
for addr in a.addr:
    page = chain.rpc('getSignaturesForAddress', [addr, dict(limit=a.sig_limit)]) or []
    for s in page:
        if s['signature'] not in seen_sig:
            seen_sig.add(s['signature'])
            sigs.append(s)
    print(addr, 'signatures', len(page), flush=True)
ok = [s for s in sigs if not s.get('err')]
bad = [s for s in sigs if s.get('err')]
order = [x for pair in zip(ok, bad) for x in pair] + ok[len(bad):] + bad[len(ok):]
picked, kinds, seen, fetched = [], collections.Counter(), set(), 0
for s in order:
    if fetched >= a.fetch:
        break
    fetched += 1
    tx = chain.rpc('getTransaction', [s['signature'], dict(encoding='json', maxSupportedTransactionVersion=0)])
    if not tx:
        continue
    ixs, payer = chain.instructions(tx, pid)
    for metas, data, where, balances in ixs:
        kind = data[:8].hex()
        if kind not in want:
            continue
        key = (kind, len(metas), bool(s.get('err')))
        if kinds[key] >= a.per_kind or (kind, data.hex()) in seen:
            continue
        kinds[key] += 1
        seen.add((kind, data.hex()))
        picked.append(dict(signature=s['signature'], slot=s['slot'], failed=bool(s.get('err')), where=where,
                           metas=metas, data=data.hex(), payer=payer,
                           balances={k: v for k, v in balances.items() if k in {m[0] for m in metas}}))
print('fetched', fetched, 'picked', len(picked), dict(collections.Counter(p['data'][:16] for p in picked)), flush=True)
dest = Path(a.out) / a.name
dest.mkdir(parents=True, exist_ok=True)
for fx in chain.fixtures(a.name, picked):
    blob = json.dumps(fx, sort_keys=True).encode()
    (dest / (hashlib.sha256(blob).hexdigest()[:16] + '.json')).write_text(json.dumps(fx, indent=1))
(dest / 'done.json').write_text(json.dumps(dict(instructions=len(picked), addresses=a.addr, kinds=sorted(want)), indent=1))
