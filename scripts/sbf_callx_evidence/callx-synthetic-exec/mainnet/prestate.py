"""Pre-transaction state for signer accounts the transaction itself created (public chain data only).

chain.fixtures reads the accounts' current state. A signer whose balance before the transaction was
zero (a fresh keypair such as a position NFT mint, which the instruction creates) did not exist
when the instruction ran, but its current state is the account that instruction created, so the
replay's own creation fails ("already in use"). For every fixture of <program> in mainnet/<subdir>/
(the signer-restored mainnet/<subdir>s/ copy when present), the transaction's preBalances are read
with getTransaction, and each such signer (not the fee payer, not runtime-provided) gets the state
of an address that does not exist yet: system-owned, no data, no lamports. Fixtures with such a
signer are written to mainnet/<subdir>p/<program>/ with source.prestate listing the indices.
Requests name only public transaction signatures; nothing is submitted.
Usage: prestate.py <program> <subdir>"""
import glob, json, sys
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import chain  # noqa: E402

SYSTEM = '11111111111111111111111111111111'


def main():
    prog, sub = sys.argv[1], sys.argv[2]
    out = HERE / (sub + 'p') / prog
    n = 0
    for src in sorted(glob.glob(str(HERE / sub / prog / '*.json'))):
        if src.endswith('done.json'):
            continue
        s2 = HERE / (sub + 's') / prog / Path(src).name
        use = s2 if s2.exists() else Path(src)
        d = json.loads(use.read_text())
        cand = [i for i, a in enumerate(d['accounts']) if a['signer'] and not a['known'] and a['key'] != d['payer']
                and (a['owner'] != SYSTEM or a['data'])]
        if not cand:
            continue
        tx = chain.rpc('getTransaction', [d['source']['signature'], dict(encoding='json', maxSupportedTransactionVersion=0)])
        if not tx:
            continue
        m = tx['transaction']['message']
        keys = m['accountKeys'] + (tx['meta'].get('loadedAddresses') or {}).get('writable', []) + \
            (tx['meta'].get('loadedAddresses') or {}).get('readonly', [])
        pre = dict(zip(keys, tx['meta']['preBalances']))
        done = []
        for i in cand:
            a = d['accounts'][i]
            if pre.get(a['key']) == 0:
                a['owner'], a['data'], a['lamports'] = SYSTEM, '', 0
                done.append(i)
        if not done:
            continue
        d['source'] = dict(d['source'], prestate=done,
                           prestate_note='signer with a zero balance before the transaction: created by it, so empty when the instruction ran')
        out.mkdir(parents=True, exist_ok=True)
        (out / Path(src).name).write_text(json.dumps(d, indent=1))
        n += 1
        print(Path(src).stem, d['data'][:16], 'prestate', done, flush=True)
    print(prog, sub, 'written', n)


if __name__ == '__main__':
    main()
