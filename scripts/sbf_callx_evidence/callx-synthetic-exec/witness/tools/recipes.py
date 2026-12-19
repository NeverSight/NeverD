import sys; sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.abspath(__file__)))
from ts import *
FLAGS = ('signer','writable','executable','known')
TOKEN_PROGRAMS = ('TokenkegQfeZyiNwAJbNbGKPFXCWuBvf9Ss623VQ5DA', 'TokenzQdBNbLqP5VEhdkAS6EPFLC1PHnBqCXEpPxuEb')

def place(fx, order):
    """order[i] = root index whose account state goes to position i; flags stay per position.
    A state that already sits elsewhere (a program listed twice) becomes a duplicate meta."""
    old = fx['accounts']
    new = []
    for i, j in enumerate(order):
        a = {k: v for k, v in old[j].items() if k not in FLAGS and k != 'dup_of'}
        for k in FLAGS:
            a[k] = old[i][k]
        new.append(a)
    keys = [a['key'] for a in new]
    for i, a in enumerate(new):
        first = keys.index(a['key'])
        if first != i:
            a['dup_of'] = first
    fx['accounts'] = new
    return fx

def swap_layout(fx):
    """Offsets of account keys inside the swap state (account 0)."""
    d = bytes.fromhex(fx['accounts'][0]['data'])
    found = {}
    for i, a in enumerate(fx['accounts']):
        kb = b58d(a['key'])
        o = d.find(kb)
        if o >= 0:
            found.setdefault(a['key'], (o, i))
    return d, sorted((o, i, k) for k, (o, i) in found.items())

def token_ab(fx):
    d, lay = swap_layout(fx)
    toks = [(o, i) for o, i, k in lay if fx['accounts'][i]['owner'] in TOKEN_PROGRAMS and len(fx['accounts'][i]['data']) >= 330]
    mints = [(o, i) for o, i, k in lay if fx['accounts'][i]['owner'] in TOKEN_PROGRAMS and 164 <= len(fx['accounts'][i]['data']) < 330]
    return toks, mints

def set_u64(a, off, v):
    m = bytearray(bytes.fromhex(a['data']))
    m[off:off+8] = v.to_bytes(8, 'little')
    a['data'] = m.hex()

def deposit_all_zero(prog, src):
    root = realize(prog, src)
    fx = load(root)
    toks, mints = token_ab(fx)
    (oa, ia), (ob, ib) = toks[0], toks[1]
    pool = [i for o, i in mints if o > ob][0]       # pool mint follows token_b in the state
    n = len(fx['accounts'])
    user = [i for i in (3, 4, 5, 6) if i not in (ia, ib)]
    order = list(range(n))
    order[3], order[4], order[5], order[6] = user[0], user[1], ia, ib
    assert pool == 7, (prog, 'pool mint at', pool)
    fx = place(fx, order)
    set_u64(fx['accounts'][7], 36, 0)
    fx['data'] = (bytes([2]) + (1).to_bytes(8, 'little') + (2**64-1).to_bytes(8, 'little') * 2).hex()
    return derive(prog, root, fx, 'deposit_all_zero_supply')

def place2(fx, order):
    """Like place(), but a duplicated key points at its runtime-provided (known) copy when there is one."""
    fx = place(fx, order)
    A = fx['accounts']
    for i, a in enumerate(A):
        a.pop('dup_of', None)
    for i, a in enumerate(A):
        same = [j for j, b in enumerate(A) if b['key'] == a['key'] and j != i]
        if same and not a['known']:
            known = [j for j in same if A[j]['known']]
            a['dup_of'] = (known or same)[0]
    return fx

def deposit_single_zero(prog, src):
    root = realize(prog, src)
    fx = load(root)
    toks, mints = token_ab(fx)
    (oa, ia), (ob, ib) = toks[0], toks[1]
    pool = [i for o, i in mints if o > ob][0]
    A = fx['accounts']
    n = len(A)
    tp = [i for i, a in enumerate(A) if a['known'] and a['key'] in TOKEN_PROGRAMS]
    src_i = 3                                      # the swap's user source account
    smint = A[src_i]['data'][:64]
    order = list(range(n))
    order[3], order[4], order[5], order[6] = src_i, ia, ib, pool
    fee = [i for i in range(n) if i not in (0, 1, 2, 3, ia, ib, pool) and not A[i]['known']
           and A[i]['owner'] in TOKEN_PROGRAMS and len(A[i]['data']) >= 330]
    if n >= 14:
        # newest layout: 7 destination, 8 source mint, 9 source token program, 10 pool token program
        mint_i = [i for i, a in enumerate(A) if b58d(a['key']).hex() == smint][0]
        state_tp = b58e(bytes.fromhex(A[0]['data'])[3:35])
        order[7] = fee[-1]
        order[8] = mint_i
        order[9] = [i for i in tp if A[i]['key'] == A[mint_i]['owner']][0]
        order[10] = [i for i in tp if A[i]['key'] == state_tp][0]
    else:
        order[7] = fee[-1]
        order[8] = tp[0]
    fx = place2(fx, order)
    set_u64(fx['accounts'][6], 36, 0)
    fx['data'] = (bytes([4]) + (1).to_bytes(8, 'little') + (0).to_bytes(8, 'little')).hex()
    return derive(prog, root, fx, 'deposit_single_zero_supply')

def initialize(prog, src):
    root = realize(prog, src)
    fx = load(root)
    A = fx['accounts']
    if any(a['signer'] for a in A[:8]):
        raise ValueError('signer among the first 8 accounts')
    toks, mints = token_ab(fx)
    (oa, ia), (ob, ib) = toks[0], toks[1]
    pool = [i for o, i in mints if o > ob][0]
    st = bytes.fromhex(A[0]['data'])
    n = len(A)
    tp = [i for i, a in enumerate(A) if a['known'] and a['key'] in TOKEN_PROGRAMS]
    state_tp = b58e(st[3:35])
    # the pool fee account: a token account of the pool mint named in the state
    poolkey = b58d(A[pool]['key']).hex()
    fees_acc = [i for i, a in enumerate(A) if not a['known'] and a['owner'] in TOKEN_PROGRAMS and len(a['data']) >= 330
                and a['data'][:64] == poolkey and i not in (ia, ib)]
    fee = fees_acc[0]
    users = [i for i, a in enumerate(A) if not a['known'] and a['owner'] == state_tp and len(a['data']) >= 330
             and i not in (ia, ib, fee)]
    dest = users[0]
    order = list(range(n))
    order[:8] = [0, 1, ia, ib, pool, fee, dest, [i for i in tp if A[i]['key'] == state_tp][0]]
    used = set(order[:8])
    rest = [i for i in range(n) if i not in used and not A[i]['known']]
    for pos in range(8, n):
        if A[pos]['known']:
            order[pos] = pos
        else:
            order[pos] = rest.pop(0) if rest else pos
    fx = place2(fx, order)
    B = fx['accounts']
    B[0]['data'] = '00' * len(st)
    set_u64(B[4], 36, 0)
    # destination: a fresh pool-token account of the user (mint = pool mint, empty, no
    # delegate, not native, no close authority)
    d = bytearray(bytes.fromhex(B[6]['data']))
    d[0:32] = b58d(B[4]['key'])
    d[64:72] = bytes(8)
    d[72:108] = bytes(36)
    d[109:121] = bytes(12)
    d[121:129] = bytes(8)
    d[129:165] = bytes(36)
    B[6]['data'] = d.hex()
    fees_curve = st[3 + 32 * 7: 3 + 32 * 7 + 64 + 33]
    if FEES:
        fees_curve = b''.join(v.to_bytes(8, 'little') for v in FEES) + fees_curve[64:]
    data = bytes([0, st[2]]) + fees_curve if NONCE else bytes([0]) + fees_curve
    fx['data'] = data.hex()
    return derive(prog, root, fx, 'initialize_from_pool_state')
NONCE = False
FEES = None

TAG = None
def retag(prog, src):
    root = realize(prog, src)
    fx = load(root)
    d = bytearray(bytes.fromhex(fx['data']))
    d[0] = TAG
    fx['data'] = d.hex()
    return derive(prog, root, fx, 'swap_retagged_%d' % TAG)
