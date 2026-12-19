"""Position-instruction recipe (witness recipe pda_fix) for realized mainnet seeds.

Realization gives every signer a new keypair, so two kinds of state stop matching the program's checks:

- A program-derived address seeded by a signer (the position PDA ["position", position_nft_mint] of a
  CLMM open_position) still sits at the address derived from the old key. When the program's on-chain
  IDL gives the account's PDA seeds and one seed is a realized signer, the derived fixture moves the
  account to the address derived from the realized key. Only the program can create its own PDA and
  the realized key has never been used, so the account gets the state of an address that does not
  exist yet (system-owned, no data, no lamports). An associated token account (IDL seeds under the
  ATA program, or `position_nft_account` without IDL seeds, which the instruction creates as
  ATA(owner, its NFT token program, mint)) moves the same way, and is empty when its mint is a fresh
  signer (no account yet, see mainnet/prestate.py): no token account of a mint can exist before the
  mint does.
- chain.py rebuilds a signer's token account from the transaction's token balances with an amount of
  at least 10^12 so that transfers are funded. An NFT holder account (an IDL account whose name contains
  `nft` and holds a token account) gets amount 1 instead, the NFT supply, which `amount == 1`
  constraints check.

Only data, owners, lamports and addresses of non-signer, non-runtime accounts change (verify_hits'
realizability rule). The IDL is public on-chain data (idl_fetch.py)."""
import hashlib, json, re, struct
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
import ts  # noqa: E402
from ata_sweep import pda, b58d  # noqa: E402

ATA_PROGRAM = 'ATokenGPvbdGVxr1b2hvZbsiqW5xWH25efTNsLJA8knL'
TOKEN = 'TokenkegQfeZyiNwAJbNbGKPFXCWuBvf9Ss623VQ5DA'
TOKEN22 = 'TokenzQdBNbLqP5VEhdkAS6EPFLC1PHnBqCXEpPxuEb'
SYSTEM = '11111111111111111111111111111111'


def disc(i):
    if 'discriminator' in i:
        return bytes(i['discriminator']).hex()
    return hashlib.sha256(('global:' + re.sub(r'(?<!^)(?=[A-Z])', '_', i['name']).lower()).encode()).hexdigest()[:16]


def instruction(idl, data_hex):
    for i in idl['instructions']:
        if disc(i) == data_hex[:16]:
            return i
    return None


def flat(accounts):
    out = []
    for a in accounts:
        if 'accounts' in a:  # nested account group
            out += flat(a['accounts'])
        else:
            out.append(a)
    return out


def empty(a):
    a['owner'], a['data'], a['lamports'] = SYSTEM, '', 0


def fix(fx, idl):
    """Returns (fixture, changes) or (None, []) when the IDL does not describe the instruction."""
    ins = instruction(idl, fx['data'])
    if ins is None:
        return None, []
    fx = json.loads(json.dumps(fx))
    A = fx['accounts']
    spec = flat(ins['accounts'])
    if len(spec) > len(A):
        return None, []
    index = {s['name']: j for j, s in enumerate(spec)}
    signers = {a['key'] for a in A if a['signer']}
    pid = b58d(fx['program_id'])
    changes = []
    taken = {a['key'] for a in A}
    fresh = {a['key'] for a in A if a['signer'] and a['owner'] == SYSTEM and not a['data'] and not a['lamports']}
    ata = b58d(ATA_PROGRAM)
    for j, s in enumerate(spec):
        a = A[j]
        if a['signer'] or a['known'] or a.get('dup_of') is not None:
            continue
        seeds = (s.get('pda') or {}).get('seeds')
        new, prog, mint = None, pid, None
        if seeds:
            parts, uses_signer, ok = [], False, True
            for sd in seeds:
                if sd['kind'] == 'const':
                    parts.append(bytes(sd['value']))
                elif sd['kind'] == 'account' and sd['path'] in index:
                    k = A[index[sd['path']]]['key']
                    uses_signer |= k in signers
                    parts.append(b58d(k))
                else:
                    ok = False  # argument or field seeds: never seeded by a realized signer here
            pr = (s['pda'].get('program') or {})
            if ok and uses_signer and pr.get('kind', 'const') == 'const':
                prog = bytes(pr['value']) if 'value' in pr else pid
                if prog == ata and len(parts) == 3:
                    mint = ts.b58e(parts[2])
                new = ts.b58e(pda(parts, prog))
        elif s['name'] == 'position_nft_account' and 'position_nft_mint' in index and 'position_nft_owner' in index:
            mint = A[index['position_nft_mint']]['key']
            if mint in signers:
                tp = TOKEN22 if 'token22' in ins['name'] else TOKEN
                prog = ata
                new = ts.b58e(pda([b58d(A[index['position_nft_owner']]['key']), b58d(tp), b58d(mint)], ata))
        if new and (new == a['key'] or new not in taken):
            moved = new != a['key']
            taken.add(new)
            a['key'] = new
            if prog == pid or mint in fresh:
                if a['owner'] != SYSTEM or a['data'] or a['lamports']:
                    empty(a)
                    changes.append('%d:%s %s' % (j, s['name'], 'moved, empty' if moved else 'empty'))
            elif moved:
                changes.append('%d:%s moved' % (j, s['name']))
        d = bytes.fromhex(a['data'])
        if 'nft' in s['name'] and a['owner'] in (TOKEN, TOKEN22) and len(d) >= 165 and \
                int.from_bytes(d[64:72], 'little') != 1:
            a['data'] = (d[:64] + (1).to_bytes(8, 'little') + d[72:]).hex()
            changes.append('%d:%s amount 1' % (j, s['name']))
    return fx, changes
