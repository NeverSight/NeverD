"""bs58 output handed to `String::from_utf8(..).unwrap()`: the Err arm is dead.

`<Pubkey as Display>::fmt` (and other users of bs58's `into_string`) encodes into a fresh buffer and
unwraps `String::from_utf8` on it. Every byte of the range [0, n) passed to from_utf8 is
`alphabet.encode[d]` with d <= 57 (bounds-checked): the base-58 digit loops write only [0, n), the
alphabet loop then overwrites every byte of [0, n), the reversal permutes [0, n). With an ASCII
alphabet, from_utf8 returns Ok (UTF-8: bytes below 0x80 are complete characters).

Premise E (encoder shapes, read once each): functions of the shapes in asciienc-shapes.json are such
an encoder; the entry records where the encoder gets the alphabet (a word of the builder passed in
r2, or an LDDW inside the encoder), the encode table's offset in the alphabet, and the branch that
takes the Err arm after from_utf8. Checked mechanically per program:
  - builder alphabets: the function is entered only by direct calls (no code word or vtable
    releases it), and at each direct call r2 points into the caller's frame whose 8-byte cell at
    r2 + alpha_word holds a constant A (nichedead.py's analysis of the caller);
    inline alphabets: the recorded instruction is an LDDW of a constant A;
  - the 58 bytes at A + enc_off in the image are all below 0x80;
  base64 (`expect("Invalid UTF8")` after encode_with_padding into a buffer from the allocator's
  zeroed allocation): the recorded call reaches a listed encoder shape, and each character-set table
  it loads (recorded LDDWs) is 64 ASCII bytes in the image;
  - the dead edge is the recorded Err branch.
Validation as rangedead.py: no trace takes a dead edge, every executed slot stays reachable after
reclose_up.py drops the dead edges (with the other classes' dead edges), no excluded site has a
known target. Premises of the class: E, U (reclose_up), the relocated closure's.

Usage: asciienc.py <program>...  (writes out7/asciienc/<program>.json)"""
import collections, hashlib, json, os, struct, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import nichedead as nd  # noqa: E402

M = nd.M
X = nd.X
SHAPES_FILE = Path(os.environ.get('AE_SHAPES', str(HERE / 'asciienc-shapes.json')))
SHAPES = json.loads(SHAPES_FILE.read_text())


def analyse(name, ledger):
    p = nd.Prog(name)
    im = p.im
    released = set(json.loads((M / 'relocated/out7' / (name + '.json')).read_text())['released_slots'])
    callers = collections.defaultdict(list)
    for c, t in im.calls.items():
        callers[t].append(c)
    fns = sorted(set(im.calls.values()) | released)
    dead, proven, refused = set(), [], []
    walkers = {}
    for f in fns:
        sh = p.shape(f)
        if sh not in SHAPES:
            continue
        e = SHAPES[sh]
        why = None
        alphabets = []
        if e.get('kind') == 'b64-encoder':
            continue                                   # listed for b64-caller entries only
        if e.get('kind') == 'b64-caller':
            # base64: the buffer comes zeroed from the allocator, the encoder writes only bytes of its
            # character-set tables (indices masked to 0..63) and '=' padding; every table must be 64
            # ASCII bytes
            q = f + e['encoder_call']
            g = im.calls.get(q)
            ge = SHAPES.get(p.shape(g)) if g is not None else None
            if ge is None or ge.get('kind') != 'b64-encoder':
                why = 'the encoder call does not reach a listed encoder shape'
            else:
                for rel in ge['tables']:
                    if im.ins[g + rel][0] != 0x18:
                        why = 'no lddw at encoder +%d' % rel
                        break
                    A = p.lddw(g + rel)
                    tb = p.rd(A, ge['table_len'])
                    if tb is None or any(b >= 0x80 for b in tb):
                        why = 'table at %#x not ASCII' % A
                        break
                    alphabets.append(('table', hex(A), tb.decode()))
            cs = []
        elif 'alpha_lddw' in e:
            # the alphabet is a constant inside the encoder: no caller matters
            q = f + e['alpha_lddw']
            if im.ins[q][0] != 0x18:
                why = 'no lddw at the recorded alphabet load'
            else:
                A = p.lddw(q)
                enc = p.rd(A + e['enc_off'], 58)
                if enc is None or any(b >= 0x80 for b in enc):
                    why = 'inline alphabet at %#x not 58 ASCII bytes' % A
                else:
                    alphabets.append(('inline', hex(A), enc.decode()))
            cs = []
        else:
            if f in released:
                why = 'released by a code word or vtable'
            cs = [c for c in callers.get(f, []) if c in p.reach]
            if not why and not cs:
                why = 'no reachable direct call'
        for c in cs:
            if why:
                break
            g = p.owner(c)
            if g not in walkers:
                walkers[g] = nd.Walker(p, g, 'guard').run()
            wk = walkers[g]
            st = wk.before.get(c)
            if wk.unknown or st is None:
                why = 'call %d: caller analysis incomplete' % c
                break
            r2 = st.regs[2]
            if r2 is None or r2[0] != 'fp':
                why = 'call %d: r2 %s is not an own-frame pointer' % (c, r2)
                break
            a = st.cells.get(r2[1] + e['alpha_word'])
            if a is None or a[0] != 'k':
                why = 'call %d: alphabet word %s not a constant' % (c, a)
                break
            enc = p.rd(a[1] + e['enc_off'], 58)
            if enc is None or any(b >= 0x80 for b in enc):
                why = 'call %d: alphabet at %#x not 58 ASCII bytes' % (c, a[1])
                break
            alphabets.append((c, hex(a[1]), enc.decode()))
        if why:
            refused.append(dict(function=f, shape=sh, why=why))
            continue
        b, t = f + e['err_edge'][0], f + e['err_edge'][1]
        assert t in im.after.get(b, []), (name, f, b, t)
        dead.add((b, t))
        proven.append(dict(function=f, shape=sh, callers=alphabets, dead_edge=(b, t)))
    res = dict(proven=proven, refused=refused, dead_edges=sorted(dead))
    if not dead:
        res['skipped'] = 'no encoder proven' if (proven or refused) else 'no listed encoder shape'
        return res
    from ipcp_ms import traces_for
    import reclose_up
    from rangedead import known_targets
    executed_edges, executed_slots = set(), set()
    for tr in traces_for(name, X, M):
        data = Path(tr).read_bytes()
        prev = None
        for o in range(0, len(data) - 95, 96):
            pc = struct.unpack_from('<Q', data, o + 88)[0]
            executed_slots.add(pc)
            if prev is not None:
                executed_edges.add((prev, pc))
            prev = pc
    bad = sorted(x for x in dead if x in executed_edges)
    if bad:
        res['skipped'] = 'a trace takes an edge judged dead'
        res['edges'] = bad
        return res
    other = set()
    for d_ in ('rangedead', 'fmtguard', 'builderalt', 'utf8dead', 'iocustom', 'iokind', 'tuplecomma', 'vtup',
               'backiter', 'fmtguard-g', 'builderalt-g', 'nichedead'):
        fp_ = M / 'relocated/out7' / d_ / (name + '.json')
        if fp_.exists():
            j = json.loads(fp_.read_text())
            if not j.get('skipped'):
                de = j.get('dead_edges', [])
                if isinstance(de, list):
                    other |= {tuple(x) for x in de if isinstance(x, (list, tuple)) and len(x) == 2}
    R0 = reclose_up.closure(name, frozenset(other))
    R1 = reclose_up.closure(name, frozenset(other | dead))
    missing = sorted(q for q in executed_slots if q in im.starts and q not in R1)
    if missing:
        res['skipped'] = 'executed slots unreached without the dead edges'
        res['slots'] = missing[:10]
        return res
    bound = sorted(s for s, r in ledger[name].items()
                   if r['disposition'] in ('relocated_closure_target_bound', 'ascii_encoder_unreachable'))
    excluded = [s for s in bound if s in R0 and s not in R1]
    known = [s for s in excluded if known_targets(ledger[name][s])]
    if known:
        res['skipped'] = 'would exclude a site with a known target'
        res['sites'] = known
        return res
    res.update(excluded=excluded, bound=len(bound), other_dead_edges=len(other),
               reached_before=len(R0), reached_after=len(R1), executed_slots=len(executed_slots))
    return res


def main():
    ledger = collections.defaultdict(dict)
    for r in map(json.loads, open(M / 'final/confirmed.jsonl')):
        ledger[r['sample']][r['slot']] = r
    outd = Path(os.environ.get('AE_OUT', str(M / 'relocated/out7/asciienc')))
    outd.mkdir(parents=True, exist_ok=True)
    for n in sys.argv[1:]:
        res = analyse(n, ledger)
        res['code_sha256'] = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
        res['nichedead_sha256'] = hashlib.sha256((HERE / 'nichedead.py').read_bytes()).hexdigest()
        res['shapes_sha256'] = hashlib.sha256(SHAPES_FILE.read_bytes()).hexdigest()
        (outd / (n + '.json')).write_text(json.dumps(res, indent=1, default=str) + '\n')
        print(n, res.get('skipped') or 'excluded %d of %d bound-only' % (len(res['excluded']), res['bound']),
              'proven %d refused %d' % (len(res['proven']), len(res['refused'])), flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
