"""Fixtures from real mainnet instructions (public chain data only).

For a program, recent transaction signatures (successful and failed) are
read from a public RPC endpoint; every instruction that targets the program,
top-level or inner (most DEX swaps arrive by CPI from a router), is taken
with its original account metas and data. The accounts' current state is
read with getMultipleAccounts, and the instruction becomes a replayer
fixture: the same program, accounts, flags and data, executed from the
program entry in LiteSVM with our frozen binary. Nothing is submitted.

Runtime-provided accounts (sysvars, builtins, the token programs, the
program itself) are left to the runtime; every other account carries the
state the chain returned, with one reconstruction: a token account that the
transaction's own token balances describe (pre or post) but that no longer
exists, or that belongs to a transaction signer, is rebuilt in the standard
SPL layout from those balances (mint, owner, an amount covering both
recorded balances), since routers create and close such accounts inside the
transaction. Pool and vault accounts keep the chain's state. Requests name
only public program and account addresses."""
import base64, collections, hashlib, json, sys, time, urllib.error, urllib.request
from pathlib import Path

RPC = 'https://api.mainnet-beta.solana.com'
HERE = Path(__file__).resolve().parent
X = HERE.parent
PROGRAMS = {l.split('\t')[0]: l.rstrip('\n').split('\t') for l in open(X / 'programs.tsv')}
B58 = '123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz'
RUNTIME_PREFIXES = ('Sysvar', 'ComputeBudget', 'BPFLoader', 'NativeLoader', 'LoaderV4', 'Ed25519SigVerify',
                    'KeccakSecp256k1', 'Secp256r1SigVerify', 'AddressLookupTab1e', 'Config1111', 'Vote1111',
                    'Stake1111', 'StakeConfig', 'Feature1111', '1nc1nerator')
RUNTIME_KEYS = {'11111111111111111111111111111111', 'TokenkegQfeZyiNwAJbNbGKPFXCWuBvf9Ss623VQ5DA',
                'TokenzQdBNbLqP5VEhdkAS6EPFLC1PHnBqCXEpPxuEb', 'ATokenGPvbdGVxr1b2hvZbsiqW5xWH25efTNsLJA8knL',
                'Memo1UhkJRfHyvLMcVucJwxXeuD728EqVDDwQDxFMNo', 'MemoSq4gqABAXKb96qnH8TysNcWxMyWCqXgDLGmfcHr'}
_last = [0.0]
_spacing = [0.6]


def rpc(method, params, tries=10):
    """One JSON-RPC call. A 429 widens this process's spacing between calls
    and backs off; the spacing relaxes again after successes."""
    for k in range(tries):
        wait = _spacing[0] - (time.time() - _last[0])
        if wait > 0:
            time.sleep(wait)
        _last[0] = time.time()
        req = urllib.request.Request(RPC, data=json.dumps(dict(jsonrpc='2.0', id=1, method=method, params=params)).encode(),
                                     headers={'Content-Type': 'application/json'})
        try:
            with urllib.request.urlopen(req, timeout=40) as r:
                doc = json.loads(r.read())
        except urllib.error.HTTPError as e:
            if e.code == 429:
                _spacing[0] = min(_spacing[0] * 1.5, 8.0)
                time.sleep(5 * (k + 1))
                continue
            time.sleep(2 * (k + 1))
            continue
        except Exception:  # noqa: BLE001 - network: back off and retry
            time.sleep(2 * (k + 1))
            continue
        if 'error' in doc:
            if doc['error'].get('code') in (429, -32429, -32005):
                _spacing[0] = min(_spacing[0] * 1.5, 8.0)
                time.sleep(5 * (k + 1))
                continue
            return None
        _spacing[0] = max(0.6, _spacing[0] * 0.97)
        return doc['result']
    return None


def b58decode(s):
    n = 0
    for c in s:
        n = n * 58 + B58.index(c)
    raw = n.to_bytes((n.bit_length() + 7) // 8, 'big') if n else b''
    return b'\0' * (len(s) - len(s.lstrip('1'))) + raw


def runtime(key, program_id):
    return key == program_id or key in RUNTIME_KEYS or key.startswith(RUNTIME_PREFIXES)


def instructions(tx, program_id):
    """(accounts as (key, signer, writable), data bytes, where) for every
    instruction of tx that targets program_id."""
    msg = tx['transaction']['message']
    meta = tx['meta']
    keys = msg['accountKeys'] + meta.get('loadedAddresses', {}).get('writable', []) + \
        meta.get('loadedAddresses', {}).get('readonly', [])
    h = msg['header']
    nsig, ro_signed, ro_unsigned = h['numRequiredSignatures'], h['numReadonlySignedAccounts'], h['numReadonlyUnsignedAccounts']
    nstatic = len(msg['accountKeys'])
    nwlut = len(meta.get('loadedAddresses', {}).get('writable', []))

    def writable(i):
        if i < nsig:
            return i < nsig - ro_signed
        if i < nstatic:
            return i < nstatic - ro_unsigned
        return i < nstatic + nwlut

    out = []
    balances = {}
    signers = set(keys[:nsig])
    for b in (meta.get('preTokenBalances') or []) + (meta.get('postTokenBalances') or []):
        k = keys[b['accountIndex']]
        prev = balances.get(k)
        amt = int(b['uiTokenAmount']['amount'])
        if prev is None or amt > prev['amount']:
            balances[k] = dict(mint=b['mint'], owner=b.get('owner'), program=b.get('programId', 'TokenkegQfeZyiNwAJbNbGKPFXCWuBvf9Ss623VQ5DA'),
                               amount=amt, user=b.get('owner') in signers)
    tops = msg['instructions']
    for t, ix in enumerate(tops):
        if keys[ix['programIdIndex']] == program_id:
            out.append(([(keys[i], i < nsig, writable(i)) for i in ix['accounts']], b58decode(ix['data']), 'top'))
    for inner in meta.get('innerInstructions') or []:
        for ix in inner['instructions']:
            if keys[ix['programIdIndex']] == program_id:
                # Inner metas keep the transaction's signer view; an account
                # a router signed for as a PDA is not marked.
                out.append(([(keys[i], i < nsig, writable(i)) for i in ix['accounts']], b58decode(ix['data']),
                            'inner:%d' % inner['index']))
    return [(m, d, w, balances) for m, d, w in out], keys[0]


def collect(name, want=120, per_kind=6, fetch=80, pages=1):
    _, fname, pid, loader, sha = PROGRAMS[name]
    sigs, before = [], None
    for _ in range(pages):
        opts = dict(limit=1000)
        if before:
            opts['before'] = before
        page = rpc('getSignaturesForAddress', [pid, opts]) or []
        sigs += page
        if len(page) < 1000:
            break
        before = page[-1]['signature']
    picked, kinds, seen = [], collections.Counter(), set()
    # Successful and failed transactions interleaved: failed ones reach
    # error paths, but many failed before ever invoking the program.
    ok = [s for s in sigs if not s.get('err')]
    bad = [s for s in sigs if s.get('err')]
    order = [x for pair in zip(ok, bad) for x in pair] + ok[len(bad):] + bad[len(ok):]
    fetched = 0
    for s in order:
        if len(picked) >= want or fetched >= fetch:
            break
        fetched += 1
        tx = rpc('getTransaction', [s['signature'], dict(encoding='json', maxSupportedTransactionVersion=0)])
        if not tx:
            continue
        ixs, payer = instructions(tx, pid)
        for metas, data, where, balances in ixs:
            kind = data[:8].hex() if len(data) >= 8 else data[:1].hex()
            key = (kind, len(metas), bool(s.get('err')))
            if kinds[key] >= per_kind or (kind, data.hex()) in seen:
                continue
            kinds[key] += 1
            seen.add((kind, data.hex()))
            picked.append(dict(signature=s['signature'], slot=s['slot'], failed=bool(s.get('err')), where=where,
                               metas=metas, data=data.hex(), payer=payer,
                               balances={k: v for k, v in balances.items() if k in {m[0] for m in metas}}))
            if len(picked) >= want:
                break
    return picked


NATIVE_MINT = 'So11111111111111111111111111111111111111112'
TOKEN_RENT = 2039280


def token_account(b):
    """SPL token account (165 bytes): mint, owner, amount, no delegate,
    initialized, native for wrapped SOL, no close authority."""
    amount = max(b['amount'] * 2, 10 ** 12)
    native = b['mint'] == NATIVE_MINT
    data = b58decode(b['mint']).rjust(32, b'\0') + b58decode(b['owner']).rjust(32, b'\0') + amount.to_bytes(8, 'little')
    data += bytes(36)                                   # delegate: None
    data += bytes([1])                                  # state: Initialized
    data += (bytes([1, 0, 0, 0]) + TOKEN_RENT.to_bytes(8, 'little')) if native else bytes(12)
    data += bytes(8) + bytes(36)                        # delegated amount, close authority
    assert len(data) == 165
    lamports = TOKEN_RENT + (amount if native else 0)
    return dict(owner=b['program'], lamports=min(lamports, 10 ** 15), data=data.hex(), executable=False)


def fixtures(name, picked):
    _, fname, pid, loader, sha = PROGRAMS[name]
    keys = sorted({k for p in picked for k, _, _ in p['metas']} | {p['payer'] for p in picked})
    state = {}
    for i in range(0, len(keys), 100):
        chunk = keys[i:i + 100]
        res = rpc('getMultipleAccounts', [chunk, dict(encoding='base64')])
        if not res:
            continue
        for k, v in zip(chunk, res['value']):
            state[k] = v
    out = []
    for p in picked:
        accts = []
        for k, signer, writable in p['metas']:
            v = state.get(k)
            known = runtime(k, pid)
            b = p['balances'].get(k)
            rebuilt = False
            if b and b.get('owner') and (v is None or v['owner'] != b['program'] or b['user']):
                acct = dict(key=k, **token_account(b))
                rebuilt = True
            elif v is None:
                acct = dict(key=k, owner='11111111111111111111111111111111', lamports=0, data='', executable=False)
            else:
                acct = dict(key=k, owner=v['owner'], lamports=v['lamports'],
                            data=base64.b64decode(v['data'][0]).hex(), executable=v['executable'])
            if rebuilt:
                acct['rebuilt'] = 'token account from the transaction token balances'
            # Signers fund the replay as they funded the original.
            if signer and not known and acct['owner'] == '11111111111111111111111111111111':
                acct['lamports'] = max(acct['lamports'], 10 ** 12)
            # A program account from the chain is real, not fabricated, but
            # the replayer cannot load its code; let the runtime decide.
            if acct['executable']:
                known = True
            accts.append(dict(acct, known=known, signer=signer, writable=writable))
        fx = dict(accounts=accts, data=p['data'], payer=p['payer'], program_id=pid, elf_sha256=sha,
                  source=dict(kind='mainnet-instruction', signature=p['signature'], slot=p['slot'], failed=p['failed'],
                              where=p['where'], state='current account state via getMultipleAccounts'))
        out.append(fx)
    return out


if __name__ == '__main__':
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('names', nargs='+')
    ap.add_argument('--want', type=int, default=30)
    ap.add_argument('--per-kind', type=int, default=6)
    ap.add_argument('--fetch', type=int, default=80)
    ap.add_argument('--pages', type=int, default=1)
    a = ap.parse_args()
    out = Path(a.out)
    names = a.names
    for name in names:
        dest = out / name
        if (dest / 'done.json').exists():
            continue
        dest.mkdir(parents=True, exist_ok=True)
        picked = collect(name, want=a.want, per_kind=a.per_kind, fetch=a.fetch, pages=a.pages)
        fxs = fixtures(name, picked)
        for fx in fxs:
            blob = json.dumps(fx, sort_keys=True).encode()
            (dest / (hashlib.sha256(blob).hexdigest()[:16] + '.json')).write_text(json.dumps(fx, indent=1))
        (dest / 'done.json').write_text(json.dumps(dict(instructions=len(fxs), failed=sum(f['source']['failed'] for f in fxs)), indent=1))
        print(name, len(fxs), sum(f['source']['failed'] for f in fxs), flush=True)
