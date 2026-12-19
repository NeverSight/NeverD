"""Fetch an Anchor program's on-chain IDL (public data): the IDL account is
create_with_seed(find_program_address([], program_id), "anchor:idl", program_id); its data is
8-byte discriminator, 32-byte authority, u32 length, zlib-compressed JSON.
Usage: idl_fetch.py <program_id> <out.json>"""
import base64, hashlib, json, sys, urllib.request, zlib

RPC = 'https://api.mainnet-beta.solana.com'
B58 = '123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz'
P = 2 ** 255 - 19
D = -121665 * pow(121666, P - 2, P) % P


def b58d(s):
    n = 0
    for c in s:
        n = n * 58 + B58.index(c)
    return n.to_bytes(32, 'big')


def b58e(b):
    n = int.from_bytes(b, 'big')
    s = ''
    while n:
        n, r = divmod(n, 58)
        s = B58[r] + s
    return '1' * (len(b) - len(b.lstrip(b'\0'))) + s


def on_curve(b):
    y = int.from_bytes(b, 'little') & ((1 << 255) - 1)
    if y >= P:
        return False
    x2 = (y * y - 1) * pow(D * y * y + 1, P - 2, P) % P
    if x2 == 0:
        return True
    x = pow(x2, (P + 3) // 8, P)
    if (x * x - x2) % P:
        x = x * pow(2, (P - 1) // 4, P) % P
    return (x * x - x2) % P == 0


def find_program_address(seeds, pid):
    for bump in range(255, -1, -1):
        h = hashlib.sha256(b''.join(seeds) + bytes([bump]) + pid + b'ProgramDerivedAddress').digest()
        if not on_curve(h):
            return h, bump
    raise ValueError


def rpc(method, params):
    req = urllib.request.Request(RPC, data=json.dumps(dict(jsonrpc='2.0', id=1, method=method, params=params)).encode(),
                                 headers={'Content-Type': 'application/json'})
    with urllib.request.urlopen(req, timeout=40) as r:
        return json.loads(r.read()).get('result')


pid = b58d(sys.argv[1])
base, _ = find_program_address([], pid)
addr = hashlib.sha256(base + b'anchor:idl' + pid).digest()
print('idl account', b58e(addr))
res = rpc('getAccountInfo', [b58e(addr), dict(encoding='base64')])
if not res or not res.get('value'):
    print('no IDL account')
    sys.exit(1)
data = base64.b64decode(res['value']['data'][0])
n = int.from_bytes(data[40:44], 'little')
idl = json.loads(zlib.decompress(data[44:44 + n]))
open(sys.argv[2], 'w').write(json.dumps(idl, indent=1))
print('instructions', [i['name'] for i in idl.get('instructions', [])])
print('accounts', [a['name'] for a in idl.get('accounts', [])])
