"""Print the rodata strings each function references (lddw address + mov r3/len)."""
import bisect, json, re, struct, sys

so, static_dir = sys.argv[1:3]
fns = [int(x) for x in sys.argv[3:]]
elf = open(so, 'rb').read()
shoff, = struct.unpack_from('<Q', elf, 0x28)
shentsize, shnum, shstrndx = struct.unpack_from('<HHH', elf, 0x3a)
def sh(i):
    return struct.unpack_from('<IIQQQQIIQQ', elf, shoff + i * shentsize)
stroff = sh(shstrndx)[4]
secs = {}
for i in range(shnum):
    h = sh(i)
    name = elf[stroff + h[0]:elf.index(b'\0', stroff + h[0])].decode()
    secs[name] = (h[3], h[4], h[5])  # addr, offset, size
def read(vaddr, n):
    # Programs are mapped at 0x100000000 + section virtual address.
    va = vaddr - 0x100000000
    for name, (addr, off, size) in secs.items():
        if addr <= va < addr + size and name.startswith(('.rodata', '.data.rel.ro')):
            return elf[off + va - addr: off + va - addr + n]
    return None
st = json.load(open(static_dir + '/static.json'))
fpcs = sorted(pc for pc, _ in st['functions'])
asm = open(static_dir + '/program.asm').read().split('\n')
# Index function bodies in the disassembly.
bodies = {}; cur = None
for line in asm:
    m = re.match(r'function_(\d+):', line)
    if m:
        cur = int(m.group(1)); bodies[cur] = []
    elif cur is not None and line.strip():
        bodies[cur].append(line.strip())
for f in fns:
    out = []
    lines = bodies.get(f, [])
    for i, l in enumerate(lines):
        m = re.match(r'lddw r(\d+), (0x[0-9a-f]+)', l)
        if not m:
            continue
        v = int(m.group(2), 16)
        n = None
        for nxt in lines[i + 1:i + 4]:
            k = re.match(r'mov64 r\d+, (\d+)$', nxt)
            if k:
                n = int(k.group(1)); break
        data = read(v, min(n or 48, 200))
        if data is None:
            continue
        s = data.split(b'\0')[0] if n is None else data
        if s and all(32 <= c < 127 for c in s):
            out.append(s.decode())
    print(f, len(lines), out[:12])
