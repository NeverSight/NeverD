"""Discriminators of IDL instructions by name (new IDLs carry them; for older ones Anchor's rule:
sha256("global:" + snake_case name)[:8]). Usage: idl_kinds.py <idl.json> <name,...> | --all-except <name,...>"""
import hashlib, json, re, sys


def disc(i):
    if 'discriminator' in i:
        return bytes(i['discriminator']).hex()
    snake = re.sub(r'(?<!^)(?=[A-Z])', '_', i['name']).lower()
    return hashlib.sha256(('global:' + snake).encode()).hexdigest()[:16]


idl = json.load(open(sys.argv[1]))
if sys.argv[2] == '--all-except':
    skip = set(sys.argv[3].split(','))
    print(','.join(disc(i) for i in idl['instructions'] if i['name'] not in skip))
else:
    want = sys.argv[2].split(',')
    by = {i['name']: disc(i) for i in idl['instructions']}
    print(','.join(by[n] for n in want))
