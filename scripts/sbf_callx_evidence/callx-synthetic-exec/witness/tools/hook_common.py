"""Shared pieces of the Token-2022 transfer-hook recipes (hook_dbc.py, hook_dlmm.py, hook_orca.py).

add_hook gives a Token-2022 mint a TransferHook extension (type 14, length 64: authority none,
program id HOOK_PROGRAM), or points an existing one at HOOK_PROGRAM; a bare 82-byte mint is first
padded to the extension layout (zeros to 165, account type 1). OTHER is the key of the unrelated
account the recipes pass as the hook accounts, so `add_extra_accounts_for_execute_cpi` does not
find the hook program and returns TransferHookError::IncorrectAccount (ProgramError::Custom)."""
HOOK_PROGRAM = bytes(range(1, 33))
OTHER = bytes([0xa5] * 32)
T22 = 'TokenzQdBNbLqP5VEhdkAS6EPFLC1PHnBqCXEpPxuEb'
SPL = 'TokenkegQfeZyiNwAJbNbGKPFXCWuBvf9Ss623VQ5DA'
SYSTEM = '11111111111111111111111111111111'


def add_hook(data):
    d = bytearray(data)
    if len(d) == 82:
        d += bytes(165 - 82) + bytes([1])
    if len(d) < 166 or d[165] != 1:
        return None
    o = 166
    while o + 4 <= len(d):
        t, l = int.from_bytes(d[o:o + 2], 'little'), int.from_bytes(d[o + 2:o + 4], 'little')
        if t == 0 and l == 0:
            break
        if t == 14:
            v = o + 4
            if bytes(d[v + 32:v + 64]) == HOOK_PROGRAM:
                return None
            d[v + 32:v + 64] = HOOK_PROGRAM
            return bytes(d)
        o += 4 + l
    return bytes(d[:o] + (14).to_bytes(2, 'little') + (64).to_bytes(2, 'little') + bytes(32) + HOOK_PROGRAM + d[o:])


def token_account(b58d, mint, owner, amount, native=None):
    """165-byte SPL token account: mint, owner, amount, no delegate, initialized, optional native
    reserve, no close authority."""
    d = b58d(mint) + b58d(owner) + amount.to_bytes(8, 'little') + bytes(36) + bytes([1])
    d += (bytes([1, 0, 0, 0]) + native.to_bytes(8, 'little')) if native is not None else bytes(12)
    d += bytes(8) + bytes(36)
    assert len(d) == 165
    return d.hex()
