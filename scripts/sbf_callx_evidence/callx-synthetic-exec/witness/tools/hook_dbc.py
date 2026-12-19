"""meteora-dbc transfer-hook witness (Swap2WithTransferHook on a TransferHookPool).

Seed: mainnet/m2/meteora-dbc/8a998d8f4c6bde0b.json, a `swap` in the transaction that created a
Token-2022 pool, so the base mint (account 7) is a writable signer holding Token-2022 data (the hook
entry point requires a writable base mint; flags cannot change). Derived fixture:
- pool (2): TransferHookPool discriminator (same PoolState layout as VirtualPool), is_migrated and
  migration_progress 0, quote_reserve one below the config's migration_quote_threshold (the curve is
  not complete); offsets from the on-chain IDL's VirtualPool / PoolConfig;
- base mint (7): TransferHook extension with an arbitrary program id (hook_common.add_hook);
- input (3): the payer's Token-2022 account of the base mint holding 10^12; output (4): the payer's
  native wSOL account;
- instruction data: Swap2WithTransferHook (`b75d992818e6c297`), amount_0 10^6, amount_1 0, swap mode
  0, TransferHookAccountsInfo with one slice (TransferHookBase, length 1); one unrelated account
  appended as the hook accounts.
Selling base makes the hook transfer the first transfer, so add_extra_accounts_for_execute_cpi
returns TransferHookError::IncorrectAccount before any CPI and the Anchor entry logs the
ProgramError with {:?} and {}. Usage: hook_dbc.py [witness dir] (default witness/w2probe)"""
import hashlib, json, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import ts  # noqa: E402
import ata_sweep  # noqa: E402
from hook_common import add_hook, token_account, OTHER, T22, SPL, SYSTEM  # noqa: E402
X = ts.X
ts.W = Path(sys.argv[1]) if len(sys.argv) > 1 else X / 'witness' / 'w2probe'
SRC = X / 'mainnet/m2/meteora-dbc/8a998d8f4c6bde0b.json'


def main():
    root = ts.realize('meteora-dbc', SRC)
    fx, ch = ata_sweep.fix(ts.load(root))
    A = fx['accounts']
    payer = fx['payer']
    cfg = bytes.fromhex(A[1]['data'])
    p = bytearray(bytes.fromhex(A[2]['data']))
    p[0:8] = hashlib.sha256(b'account:TransferHookPool').digest()[:8]
    p[305] = 0
    p[308] = 0
    p[240:248] = (int.from_bytes(cfg[264:272], 'little') - 1).to_bytes(8, 'little')
    p[344:352] = bytes(8)
    A[2]['data'] = bytes(p).hex()
    A[3].update(owner=T22, data=token_account(ts.b58d, A[7]['key'], payer, 10 ** 12), lamports=2039280)
    A[4].update(owner=SPL, data=token_account(ts.b58d, A[8]['key'], payer, 0, 2039280), lamports=2039280)
    A[7]['data'] = add_hook(bytes.fromhex(A[7]['data'])).hex()
    fx['data'] = (bytes.fromhex('b75d992818e6c297') + (10 ** 6).to_bytes(8, 'little') + bytes(8) + bytes([0])
                  + (1).to_bytes(4, 'little') + bytes([0, 1])).hex()
    A.append(dict(key=ts.b58e(OTHER), known=False, owner=SYSTEM, lamports=0, data='', executable=False,
                  signer=False, writable=False))
    fp, res, err = ts.derive('meteora-dbc', root, fx, 'ata_fix %s; hook_dbc.py: TransferHookPool, curve below the '
                             'migration threshold, payer base/wSOL accounts, TransferHook extension on the base '
                             'mint, Swap2WithTransferHook with one TransferHookBase slice of an unrelated account' % ch)
    print(fp, sorted({s for s, t, st in res['pairs']}) if res else err[-300:])


if __name__ == '__main__':
    main()
