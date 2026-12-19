"""Check an abstract-interpretation result against every trace of the program: executed pcs
must be reached, executed (CALLX, target) pairs predicted, and stores flagged as unbounded must
hit the input region."""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import sys, json, struct, os, collections
from pathlib import Path
M = Path((_SBF_EVIDENCE + '/callx-memory-paths'))
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import entry
from ipcp_ms import traces_for
for n in sys.argv[1:]:
    r = json.load(open('/tmp/fr/ai/%s.json' % n))
    im = entry.Image(n)
    reached = set(r['reached'])
    callx = {int(k): set(v) for k, v in r['callx'].items()}
    helpers = {int(k) for k in r['helpers']}
    # pcs inside intercepted helpers
    hp = set()
    for g in helpers:
        seen, todo = set(), [g]
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in im.starts: continue
            seen.add(pc)
            if im.op[im.ins[pc][0]][1] == 'Exit': continue
            todo.extend(im.after[pc])
        hp |= seen
    w = set(r['w_events'])
    miss_pc = collections.Counter(); miss_t = collections.Counter(); wbad = collections.Counter(); rows = 0
    first_miss = {}
    for tr in traces_for(n, X, M):
        data = Path(tr).read_bytes()
        prev = None
        for o in range(0, len(data) - 95, 96):
            regs = struct.unpack_from('<12Q', data, o)
            pc = regs[11]; rows += 1
            if pc not in reached and pc not in hp:
                miss_pc[pc] += 1
                first_miss.setdefault(pc, (tr, o // 96, prev))
            if prev is not None and prev in callx and pc != prev + 1 and pc not in callx[prev]:
                miss_t[(prev, pc)] += 1
            if prev is not None and im.ins[prev][0] == 0x8d and prev not in callx and pc != prev + 1:
                miss_t[(prev, pc, 'site-unpredicted')] += 1
            if pc in w:
                op, d, s, off, imm = im.ins[pc]
                if im.op[op][1] == 'Store':
                    a = (regs[d] + off) & ((1 << 64) - 1)
                    if a >> 32 != 4:
                        wbad[(pc, hex(a))] += 1
            prev = pc
    print(n, 'rows', rows, 'missed pcs', len(miss_pc), 'missed targets', len(miss_t), 'w-violations', len(wbad))
    # earliest missed pcs (by trace order)
    ms = sorted(first_miss.items(), key=lambda kv: (kv[1][0], kv[1][1]))[:15]
    for pc, (tr, row, prev) in ms:
        print('   miss', pc, 'prev', prev, 'row', row, os.path.basename(tr))
    print('   targets', list(miss_t.items())[:10])
    print('   wbad', list(wbad.items())[:10])
