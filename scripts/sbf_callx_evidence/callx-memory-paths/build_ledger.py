"""Merge this round's evidence into the 7,574-site CALLX ledger.

Inputs (all read-only):
  base   ../callx-initializer-flow/final/confirmed.jsonl   (PR #3033 ledger)
  routes <label>-positive/<program>.json                     (native route proofs,
                                                              full + removal control,
                                                              identical in <label>-repeat)
  runs   ../callx-synthetic-exec/verify-*/ledger.jsonl       (from-entry LiteSVM
                                                              executions, replayed on an
                                                              unmodified runtime and
                                                              checked by the worker)
  relocated <dir>/<program>.json                            (callx-relocated-closure
                                                              certificates, with certify.json
                                                              from the independent checker and
                                                              trace-check.json)
Writes final/ in this directory. A from-entry execution witness is the
stronger class; a route proof is conditional on its listed route. A site
records the targets of every class it has. A relocated-closure exclusion is
conditional on its stated code-address premise; it closes an open site as
relocated_closure_unreachable and is only recorded alongside scoped targets or
a premise-free loader exclusion. Nothing is removed from the denominator.
"""
import argparse, csv, hashlib, json
from collections import Counter, defaultdict
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument('--labels', nargs='+', required=True)
ap.add_argument('--runs', nargs='*', default=[])
ap.add_argument('--relocated', type=Path)
ap.add_argument('--ipcp', type=Path, help='relocated/<dir>/ipcp.json: constant-propagation exclusions')
ap.add_argument('--fd-routes', nargs='*', default=[],
                help='<label> of certify_fd.py runs: routes certified under the frame-discipline premise')
ap.add_argument('--ipcp-ms', type=Path,
                help='relocated/<dir>/ipcp-strict.json: exclusions with memory and no-return summaries')
ap.add_argument('--projected', type=Path, nargs='*', default=[])
ap.add_argument('--range-dead', type=Path,
                help='relocated/<dir>/rangedead: exclusions from intra-procedural range analysis (rangedead.py)')
ap.add_argument('--vtflow', type=Path,
                help='relocated/<dir>/vtflow-targets: target sets from vtable-origin resolution (vtflow_targets.py)')
ap.add_argument('--vtguard', type=Path,
                help='relocated/<dir>/vtguard: target sets from the tag-guarded reading of result out-parameters (vtguard.py, vtguard_run.py)')
ap.add_argument('--absint', type=Path,
                help='relocated/<dir>/absint: validated results of the context-sensitive abstract interpretation (absint.py + ai_validate.py)')
ap.add_argument('--absint-fallback', type=Path,
                help='relocated/<dir>/absint-fb: abstract-interpretation runs in the sound fallback mode (unresolved CALLX explore their target bound)')
ap.add_argument('--io-custom', type=Path,
                help='relocated/<dir>/iocustom: io::Error Debug Custom arm dead when every formatted io::Error is a constant of another kind (iocustom.py)')
ap.add_argument('--builder-alt-g', type=Path,
                help='relocated/<dir>/builderalt-g: builderalt.py on the fmtguard_g.py spec extent (builderalt_g.py)')
ap.add_argument('--tuple-comma', type=Path,
                help='relocated/<dir>/tuplecomma: the one-field empty-name comma of DebugTuple dead (tuplecomma.py)')
ap.add_argument('--vtable-upward', type=Path,
                help='relocated/<dir>/vtup: exclusions when a vtable address releases only the methods at or above it (vtup.py, premise U)')
ap.add_argument('--vtable-split', type=Path,
                help='relocated/<dir>/vtsplit: exclusions once adjacent vtables are told apart (vtsplit.py, premise V)')
ap.add_argument('--builder-alt', type=Path,
                help='relocated/<dir>/builderalt: Debug-builder pretty branches dead outside the spec extent (builderalt.py)')
ap.add_argument('--result-niche', type=Path,
                help='relocated/<dir>/nichedead: Result::unwrap Err arms whose niche is never written (nichedead.py)')
ap.add_argument('--ascii-encoder', type=Path,
                help='relocated/<dir>/asciienc: from_utf8 unwraps of bs58 output (asciienc.py)')
ap.add_argument('--escape-char', type=Path,
                help='relocated/<dir>/escchar: the single-char escape display in <str as Debug> (escchar.py)')
ap.add_argument('--io-kind', type=Path,
                help='relocated/<dir>/iokind: io::Error drops of constant-kind errors (iokind.py)')
ap.add_argument('--panic-message', type=Path,
                help='relocated/<dir>/panicmsg: exclusions in the payload branch of <PanicInfo as Display> (panicmsg.py)')
ap.add_argument('--local-invariant', type=Path,
                help='relocated/<dir>/backiter: exclusions from a local field invariant (backiter.py)')
ap.add_argument('--utf8-dead', type=Path,
                help='relocated/<dir>/utf8dead: exclusions under the UTF-8 invariant (utf8dead.py)')
ap.add_argument('--fmt-guard', type=Path,
                help='relocated/<dir>/fmtguard: Formatter-option exclusions (specdead.py + fmtguard.py)')
ap.add_argument('--fmt-guard-g', type=Path,
                help='relocated/<dir>/fmtguard-g: Formatter-option exclusions with the guarded vtable fallback (specdead_g.py + fmtguard_g.py)')
ap.add_argument('--bounds', action='store_true',
                help='give every still-open reachable site the relocated closure target bound')
a = ap.parse_args()
E = Path(__file__).resolve().parent
base_dir = E.parent / 'callx-initializer-flow' / 'final'
out = E / 'final'
out.mkdir(exist_ok=True)

def fh(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()

rows = [json.loads(l) for l in open(base_dir / 'confirmed.jsonl')]
assert len(rows) == 7574
ledger = {(r['sample'], r['slot']): r for r in rows}
open_sites = {k for k, r in ledger.items() if r['disposition'] == 'no_target_or_unreachable_evidence'}
assert len(open_sites) == 3096
manifest = {}
for line in open(E.parent / 'callx-synthetic-exec' / 'programs.tsv'):
    name, fname, pid, loader, sha = line.rstrip('\n').split('\t')
    manifest[name] = sha

# Route proofs: positive and repeat runs must agree item by item.
routes = {}
workers = set()
for label in a.labels:
  pos, rep = E / (label + '-positive'), E / (label + '-repeat')
  pidx, ridx = json.loads((pos / 'index.json').read_text()), json.loads((rep / 'index.json').read_text())
  assert pidx == ridx, 'positive and repeat certification differ'
  worker = pidx['worker']
  workers.add(worker)
  for f in sorted(pos.glob('*.json')):
    if f.stem == 'index':
        continue
    p, r = json.loads(f.read_text()), json.loads((rep / f.name).read_text())
    assert p['items'] == r['items'] and p['worker'] == worker
    for it in p['items']:
        k = (f.stem, it['slot'])
        assert k in open_sites
        if k in routes:
            continue
        full, *controls = it['results']
        assert full['label'] == 'full' and full['status'] == 0 and full['target'] == it['target']
        assert controls and all(c['target'] != it['target'] for c in controls)
        routes[k] = dict(target=it['target'], stage=it['stage'], steps=it['steps'],
                         normal_returns=it['normal_returns'], control=controls[0]['label'],
                         evidence=f'{label}-positive/{f.name}', evidence_sha256=fh(f), label=label)

# Synthetic executions from the program entry.
runs = defaultdict(list)
for path in a.runs:
    for line in open(path):
        w = json.loads(line)
        k = (w['program'], w['slot'])
        assert k in open_sites and w['sha256'] == manifest[w['program']]
        runs[k].append(dict(w, ledger=str(Path(path).resolve().relative_to(E.parent))))

# Relocated-closure exclusions: closed native certificates that the
# independent checker accepted, with no execution leaving the reach.
relocated, relocated_meta = {}, None
if a.relocated:
    R = a.relocated.resolve()
    batch = json.loads((R / 'runs.json').read_text())
    certify = json.loads((R / 'certify.json').read_text())
    traces = json.loads((R / 'trace-check.json').read_text())
    by_name = {x['name']: x for x in batch['runs']}
    assert set(by_name) == set(manifest) and all(x['exit'] == 0 for x in batch['runs'])
    assert not traces['violations'] and traces['total']['outside_reach'] == 0
    assert traces['total']['targets_not_released'] == 0
    for name, sha in manifest.items():
        path = R / (name + '.json')
        proof, check = json.loads(path.read_text()), certify[name]
        assert by_name[name]['sha256'] == sha and proof['closed']
        assert check['error_count'] == 0 and check['sinks_equal'] and check['withheld_equal']
        for slot in proof['unreachable_slots']:
            relocated[(name, slot)] = dict(premise=proof['premise'],
                                           evidence=str(path.relative_to(E.parent)),
                                           evidence_sha256=fh(path))
    relocated_meta = dict(worker_sha256=batch['worker_sha256'], certify_sha256=fh(R / 'certify.json'),
                          trace_check_sha256=fh(R / 'trace-check.json'), trace_totals=traces['total'],
                          excluded=len(relocated))
    assert set(relocated) <= set(ledger)

new_rows = []
for k, r in ledger.items():
    if k not in open_sites:
        continue
    if k in routes:
        rt = routes[k]
        r['new_static_target'] = rt['target']
        r['route_round'] = 'memory-paths'
        r['route'] = rt
        r['route_targets'] = [rt['target']]
    if k in runs:
        r['synthetic_execution'] = runs[k]
        r['synthetic_targets'] = sorted({w['target'] for w in runs[k]})
    if k in runs or k in routes:
        r['previous_disposition'] = r['disposition']
        if k in runs:
            # Executed from the program entry on a realizable input.
            r['disposition'] = 'synthetic_execution_target'
        else:
            r['disposition'] = 'only_scoped_no_loader_disposition'
            r['best_new_scope'] = 'route_no_callback_assumption'
        targets = sorted(set(r.get('route_targets', [])) | set(r.get('synthetic_targets', [])))
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1],
                             evidence='+'.join(c for c, present in (('synthetic_execution', k in runs), ('route', k in routes)) if present),
                             targets=' '.join(map(str, targets)),
                             route_targets=' '.join(map(str, r.get('route_targets', []))),
                             synthetic_targets=' '.join(map(str, r.get('synthetic_targets', [])))))

# Projected trace origins: forks of realizable round-5 traces, accepted by the
# merged worker with every omission control.
projected = {}
for P in a.projected:
    P = P.resolve()
    cert = json.loads(P.read_text())
    for c in cert['checks']:
        if not c['accepted']:
            continue
        k = (c['sample'], c['slot'])
        assert k in open_sites
        if k in projected:
            continue
        projected[k] = dict(scope='conditional_on_projected_trace_origin_and_call_route', target=c['target'],
                            step=c['step'], trace=str(Path(c['trace']).relative_to(E.parent)),
                            trace_sha256=c['trace_sha256'], file=str(P.relative_to(E.parent)),
                            sha256=fh(P), worker_sha256=cert['worker'])
for k, info in projected.items():
    r = ledger[k]
    if r['disposition'] != 'no_target_or_unreachable_evidence':
        continue
    r['projected_origin'] = info
    r['previous_disposition'] = r['disposition']
    r['disposition'] = 'only_scoped_no_loader_disposition'
    r['best_new_scope'] = 'projected_trace_origin'
    new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='projected_origin',
                         targets=str(info['target']), route_targets='', synthetic_targets=''))

before_relocated = {k: r['disposition'] for k, r in ledger.items()}
for k, info in relocated.items():
    r = ledger[k]
    assert not r.get('observed_targets') and not r.get('synthetic_targets')
    r['relocated_closure'] = info
    if r['disposition'] == 'no_target_or_unreachable_evidence':
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'relocated_closure_unreachable'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='relocated_closure',
                             targets='', route_targets='', synthetic_targets=''))

# Constant-propagation exclusions: under the relocated closure's premises, an
# open site that no feasible path reaches once branches whose two operands are
# known constants are pruned (relocated/ipcp.py) is unreachable. The analysis
# must not have left any executed slot unreached.
ipcp = {}
if a.ipcp:
    doc = json.loads(a.ipcp.read_text())
    assert doc['totals']['programs_with_violation'] == 0
    for n, v in doc['programs'].items():
        assert not v['executed_not_reached']
        for s in v['excluded']:
            ipcp[(n, s)] = dict(pruned=v['why'][str(s)], evidence=str(a.ipcp.resolve().relative_to(E.parent)),
                                evidence_sha256=fh(a.ipcp))
    for k, info in ipcp.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] == 'no_target_or_unreachable_evidence':
            r['constant_pruning'] = info
            r['previous_disposition'] = r['disposition']
            r['disposition'] = 'relocated_closure_constant_unreachable'
            new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='constant_pruning',
                                 targets='', route_targets='', synthetic_targets=''))

# Memory-summary exclusions (relocated/ipcp_ms.py in strict mode): the same
# pruning with interprocedural summaries of what each function writes through
# its pointer arguments and whether it can return at all, so a call clobbers
# only the caller cells it can reach. Strict mode treats any write at an
# unknown offset from a frame pointer as reaching every frame, so the result
# needs no premise beyond the relocated closure's. The analysis's own slot,
# edge and value checks against the traces must all be clean.
memory = {}
if a.ipcp_ms:
    doc = json.loads(a.ipcp_ms.read_text())
    assert doc['totals']['programs_with_violation'] == 0
    for n, v in doc['programs'].items():
        assert 'error' not in v
        assert not v['executed_not_reached'] and not v['unreached_edge_count'] and not v['value_violations']
        for s in v['excluded']:
            if (n, s) not in ipcp:
                memory[(n, s)] = dict(pruned=v['why'][str(s)], evidence=str(a.ipcp_ms.resolve().relative_to(E.parent)),
                                      evidence_sha256=fh(a.ipcp_ms))
    for k, info in memory.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] == 'no_target_or_unreachable_evidence':
            r['memory_pruning'] = info
            r['previous_disposition'] = r['disposition']
            r['disposition'] = 'relocated_closure_memory_unreachable'
            new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='memory_pruning',
                                 targets='', route_targets='', synthetic_targets=''))

# Range exclusions (relocated/rangedead.py): an intra-procedural range analysis of every
# function from an unknown entry state finds branch edges no execution can take (a refined
# register range is empty); the relocated closure recomputed without them (reclose.py) no
# longer reaches the site. No premise beyond the relocated closure's. The analysis's own
# checks against the traces must be clean: every traced register value inside its range, no
# dead edge taken, every executed slot still reached, no site with a known target excluded.
range_dead = {}
if a.range_dead:
    for fp in sorted(a.range_dead.glob('*.json')):
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        assert doc['checked_values'] > 0 or not doc['excluded']
        n = fp.stem
        for s in doc['excluded']:
            range_dead[(n, s)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                      dead_edges=len(doc['dead_edges']))
    for k, info in range_dead.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] == 'no_target_or_unreachable_evidence':
            r['range_pruning'] = info
            r['previous_disposition'] = r['disposition']
            r['disposition'] = 'relocated_closure_range_unreachable'
            new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='range_pruning',
                                 targets='', route_targets='', synthetic_targets=''))

# Formatter-option exclusions (relocated/specdead.py, relocated/fmtguard.py): in a program
# where every format spec that can reach core::fmt::write is known (no spec at all, or recorded
# tables), a Formatter's options leave their defaults only inside the spec extent (the functions
# that get the Formatter of an argument paired with a table, or of pointer formatting); elsewhere
# branches on an option cannot leave the default direction, and write's spec loop is dead when no
# spec reaches it. Conditional on the
# premises listed in REPORT.md (core::fmt option semantics, type safety, undefined
# registers, vtable slot loads, frame discipline); fmtguard.py refuses a program whose
# traces take an edge it judges dead or where it would exclude a site with a known target.
fmt_guard = {}
if a.fmt_guard:
    for fp in sorted(a.fmt_guard.glob('*.json')):
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        n = fp.stem
        sd = a.fmt_guard.parent / 'specdead' / fp.name
        # the proof behind it: for every reachable write, every Arguments reaching it has no spec
        # table or one of the recorded tables (which may set widths or precisions; fmtguard confines
        # their effect to the spec extent), with a spec-entry layout derived from write's own code
        sdoc = json.loads(sd.read_text())
        assert sdoc and all((r.get('tables_known') or r.get('wp_implied')) and r.get('layout') and len(r['layout']) == 4
                            for r in sdoc if r.get('reachable', True) is not False), n
        assert doc['write'] in [r['write'] for r in sdoc], n
        extra = {}
        if doc.get('range_dead_edges'):
            rp = a.fmt_guard.parent / 'rangedead' / fp.name
            extra = dict(range_evidence=str(rp.resolve().relative_to(E.parent)), range_evidence_sha256=fh(rp))
        for s in doc['excluded']:
            fmt_guard[(n, s)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                     specdead=str(sd.resolve().relative_to(E.parent)), specdead_sha256=fh(sd),
                                     dead_edges=doc['dead_edges'], **extra)
    for k, info in fmt_guard.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] == 'no_target_or_unreachable_evidence':
            r['formatter_option_pruning'] = info
            r['previous_disposition'] = r['disposition']
            r['disposition'] = 'formatter_option_unreachable'
            new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='formatter_option_pruning',
                                 targets='', route_targets='', synthetic_targets=''))

# The same Formatter-option exclusions with specdead's vtables_at extended by the tag-guarded
# reading of result out-parameters (relocated/specdead_g.py, rerun by relocated/fmtguard_g.py into
# specdead-g/ and fmtguard-g/; zero_at also takes a word a caller loaded through a parameter, a
# stack argument, by value_ok's rule). Counted apart; the program's vtguard trace check must have
# no miss (every dispatch the guarded reading resolves).
fmt_guard_g = {}
if a.fmt_guard_g:
    for fp in sorted(a.fmt_guard_g.glob('*.json')):
        if fp.name.startswith('fmt-ptr-loads-'):
            continue
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        n = fp.stem
        sd = a.fmt_guard_g.parent / 'specdead-g' / fp.name
        sdoc = json.loads(sd.read_text())
        assert sdoc and all((r.get('tables_known') or r.get('wp_implied')) and r.get('layout') and len(r['layout']) == 4
                            for r in sdoc if r.get('reachable', True) is not False), n
        assert doc['write'] in [r['write'] for r in sdoc], n
        vg = a.fmt_guard_g.parent / 'vtguard' / fp.name
        assert json.loads(vg.read_text())['miss_count'] == 0, n
        for s_ in doc['excluded']:
            fmt_guard_g[(n, s_)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                        specdead=str(sd.resolve().relative_to(E.parent)), specdead_sha256=fh(sd),
                                        vtguard_check=str(vg.resolve().relative_to(E.parent)), vtguard_check_sha256=fh(vg),
                                        code_sha256={c: fh(E / 'relocated' / c) for c in ('vtguard.py', 'specdead_g.py', 'fmtguard_g.py', 'fmtguard.py')},
                                        dead_edges=doc['dead_edges'])
    for k, info in fmt_guard_g.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] == 'no_target_or_unreachable_evidence':
            r['formatter_option_guarded_pruning'] = info
            r['previous_disposition'] = r['disposition']
            r['disposition'] = 'formatter_option_guarded_unreachable'
            new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='formatter_option_guarded_pruning',
                                 targets='', route_targets='', synthetic_targets=''))

# Vtable-flow targets (relocated/vtflow_targets.py, specdead.vtables_at): the vtables that can
# reach the site's method load, through stores, spills, parameters (callers, argument callbacks)
# and allocation-site heap objects, give the methods it can call. A single method is the site's
# target; no method at all (every such vtable has a null entry at the loaded slot, which the code
# tests before calling) means the call never happens. Conditional on the premises listed in
# REPORT.md (type safety, argument callbacks, heap vtable fields written at initialization, slot
# loads, frame discipline, undefined registers); the program's trace check (vtflow_check.py) of
# the same resolution must have no miss.
vtflow = {}
if a.vtflow:
    for fp in sorted(a.vtflow.glob('*.json')):
        n = fp.stem
        chk = a.vtflow.parent / 'vtflow-check' / fp.name
        cdoc = json.loads(chk.read_text())
        assert cdoc['miss_count'] == 0, n
        doc = json.loads(fp.read_text())
        for s, v in doc['sites'].items():
            if len(v['targets']) > 1:
                continue
            assert v['within_slot_bound']
            if not v['targets'] and not v.get('null_guarded'):
                continue                    # no target and no null test: the call would fault
            vtflow[(n, int(s))] = dict(targets=v['targets'], vtables=v['vtables'],
                                       evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                       check=str(chk.resolve().relative_to(E.parent)), check_sha256=fh(chk))
    for k, info in vtflow.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['vtable_flow'] = info
        r['previous_disposition'] = r['disposition']
        if info['targets']:
            r['disposition'] = 'vtable_flow_target'
            r['vtable_flow_targets'] = info['targets']
            new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='vtable_flow_target',
                                 targets=' '.join(map(str, info['targets'])), route_targets='', synthetic_targets=''))
        else:
            r['disposition'] = 'vtable_flow_unreachable'
            new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='vtable_flow_unreachable',
                                 targets='', route_targets='', synthetic_targets=''))

# Tag-guarded vtable origins (relocated/vtguard.py, run and trace-checked by relocated/vtguard_run.py):
# for dispatches whose vtable comes out of a call returning an enum (Result<Box<dyn T>, E> and the
# like) through an out-pointer, the vtables the callee leaves in the payload word on the exits whose
# tag the caller's tests admit before the dispatch. A single method at the loaded slot is the
# site's target; no method at all (every such vtable has a null entry there, which the code tests
# before calling; null_guarded) means the call never happens. Same premises as the vtable-flow
# class; the program's trace check of every dispatch resolved this way must have no miss.
vtguard = {}
if a.vtguard:
    for fp in sorted(a.vtguard.glob('*.json')):
        n = fp.stem
        doc = json.loads(fp.read_text())
        assert doc['miss_count'] == 0, n
        for s, v in doc['sites'].items():
            if len(v['targets']) > 1:
                continue
            assert v['within_slot_bound']
            if not v['targets'] and not v.get('null_guarded'):
                continue
            vtguard[(n, int(s))] = dict(targets=v['targets'], vtables=v['vtables'],
                                        evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                        code_sha256={c: fh(E / 'relocated' / c) for c in ('vtguard.py', 'vtguard_run.py')})
    for k, info in vtguard.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['vtable_guard'] = info
        r['previous_disposition'] = r['disposition']
        if info['targets']:
            r['disposition'] = 'vtable_guard_target'
            r['vtable_guard_targets'] = info['targets']
            new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='vtable_guard_target',
                                 targets=' '.join(map(str, info['targets'])), route_targets='', synthetic_targets=''))
        else:
            r['disposition'] = 'vtable_guard_unreachable'
            new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='vtable_guard_unreachable',
                                 targets='', route_targets='', synthetic_targets=''))

# Context-sensitive abstract interpretation from the loader entry (relocated/absint*.py, checked by
# relocated/ai_validate*.py). Only programs whose run needed no fallback bound (no CALLX with an
# unknown target in any context) and whose validation passed count: every executed pc reached
# (with the per-depth validator: at the call depth it executed at), every executed CALLX target
# predicted, every traced register value an instruction reads inside the computed values (per
# pc, or per pc and depth), no stack store the analysis could not bound. A bound-only site the analysis
# never reaches is unreachable; one it reaches with a single target in every context has that
# target. Conditional on the premises listed in REPORT.md.
absint = {}
if a.absint:
    for fp in sorted(a.absint.glob('*.json')):
        doc = json.loads(fp.read_text())
        if not doc['passes']:
            continue
        n = doc['program']
        # the run the summary describes, and the analysis code that produced it
        run = a.absint.parent / 'absint-run' / (n + '.json')
        assert fh(run) == doc['result_sha256'], n
        code = [c for c in (E / 'relocated').glob('absint*.py') if fh(c) == doc['code_sha256']]
        assert code, (n, 'analysis code not kept')
        if doc.get('validator_sha256'):
            # summaries written by the per-depth validator name it; older ones came from
            # relocated/ai_validate-v1.py
            val = [c for c in (E / 'relocated').glob('ai_validate*.py') if fh(c) == doc['validator_sha256']]
            assert val, (n, 'validator not kept')
        # Typed dispatch (absint-v16.py and later with AITYPED): io::Error Custom payload and anyhow
        # ErrorImpl dispatches whose target register the analysis could not bound explored the
        # targets relocated/iotyped.py derives under premises C and C2 (checked on every trace). Such
        # a run counts under its own dispositions; the iotyped output it used must be the one kept
        # in relocated/out7/iotyped, produced by the kept relocated/iotyped.py.
        rdoc = json.loads(run.read_text())
        typed = rdoc.get('typed') or {}
        if typed:
            # the typed source the run names, kept in this evidence tree, produced by a kept iotyped*.py
            tp = Path(rdoc['typed_source']['path'])
            tp = E / tp.relative_to(E) if tp.is_absolute() else E / tp
            assert fh(tp) == rdoc['typed_source']['sha256'], (n, 'typed dispatch source not kept')
            tdoc = json.loads(tp.read_text())
            assert any(fh(c) == tdoc['code_sha256'] for c in (E / 'relocated').glob('iotyped*.py')), (n, 'iotyped code not kept')
            assert not tdoc.get('trace_bad_count') and tdoc.get('trace_calls') is not None, (n, 'typed dispatch trace check')
        for s, v in doc['bound_only_sites'].items():
            if v['reached'] and len(v['targets']) != 1:
                continue
            absint[(n, int(s))] = dict(reached=v['reached'], targets=v['targets'],
                                       evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                       result_sha256=doc['result_sha256'],
                                       typed_dispatch=(dict(sites=len(typed), source=str(tp.resolve().relative_to(E.parent)),
                                                            source_sha256=fh(tp), premises=sorted({x.get('premise', 'C') for x in tdoc['sites'].values()}))
                                                       if typed else None))
    for k, info in absint.items():
        r = ledger[k]
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['abstract_interpretation'] = info
        r['previous_disposition'] = r['disposition']
        sfx = '_typed' if info.get('typed_dispatch') else ''
        if info['reached']:
            r['disposition'] = 'abstract_interpretation%s_target' % sfx
            r['abstract_interpretation_targets'] = info['targets']
            new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence=r['disposition'],
                                 targets=' '.join(map(str, info['targets'])), route_targets='', synthetic_targets=''))
        else:
            r['disposition'] = 'abstract_interpretation%s_unreachable' % sfx
            new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence=r['disposition'],
                                 targets='', route_targets='', synthetic_targets=''))

# UTF-8 invariant exclusions (relocated/utf8dead.py): core's <str as Debug>::fmt slices its
# string only at positions its own char walk produced, so on valid UTF-8 (premise S: every &str
# is valid UTF-8, as the language requires) its calls to core::str::slice_error_fail never run.
# The relocated closure recomputed without those calls (and without rangedead.py's premise-free
# dead edges) no longer reaches the site. The analysis's checks against the traces must be clean:
# no dead edge taken, every executed slot still reached, no site with a known target excluded.
utf8_dead = {}
if a.utf8_dead:
    for fp in sorted(a.utf8_dead.glob('*.json')):
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        n = fp.stem
        for s in doc['excluded']:
            utf8_dead[(n, s)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                     premise=doc['premise'], dead_edges=len(doc['dead_edges']))
    for k, info in utf8_dead.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['utf8_invariant'] = info
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'utf8_invariant_unreachable'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='utf8_invariant_unreachable',
                             targets='', route_targets='', synthetic_targets=''))

# Local field invariants (relocated/backiter.py): a field of a function-local struct that only its
# own function and the callees it hands the struct to write, and none of them stores anything but 0
# into it, stays 0; the CALLX guarded by a null test on it never run. Checked by flow-sensitive
# propagation over registers and frame slots with computed write extents for other callees, under
# premise R (a function writes a caller's local only through a reference to it, inside the
# referenced object); the analysis's checks against the traces must be clean.
local_inv = {}
if a.local_invariant:
    for fp in sorted(a.local_invariant.glob('*.json')):
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        n = fp.stem
        for s in doc['excluded']:
            local_inv[(n, s)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                     premise=doc['premise'], dead_edges=len(doc['dead_edges']))
    for k, info in local_inv.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['local_invariant'] = info
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'local_invariant_unreachable'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='local_invariant_unreachable',
                             targets='', route_targets='', synthetic_targets=''))

# Panic-message exclusions (relocated/panicmsg.py): the only PanicInfo that reaches
# <PanicInfo as Display>::fmt is the one core::panicking::panic_fmt builds, whose message slot is
# its `&fmt::Arguments` argument, so the payload branch (message None) never runs (premise N: a
# reference is never null). The call chain is checked mechanically; the analysis's checks against
# the traces must be clean.
panic_msg = {}
if a.panic_message:
    for fp in sorted(a.panic_message.glob('*.json')):
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        n = fp.stem
        for s in doc['excluded']:
            panic_msg[(n, s)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                     premise=doc['premise'], dead_edges=len(doc['dead_edges']))
    for k, info in panic_msg.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['panic_message'] = info
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'panic_message_unreachable'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='panic_message_unreachable',
                             targets='', route_targets='', synthetic_targets=''))

# Constant-kind io::Error exclusions (relocated/iokind.py): where the dropped io::Error was built by
# a helper that allocates a fresh object and stores its constant argument as the repr, the tag test
# is decided and the Custom-payload drop never runs. Flow-sensitive propagation with helper
# summaries under premise R; the analysis's checks against the traces must be clean.
io_kind = {}
if a.io_kind:
    for fp in sorted(a.io_kind.glob('*.json')):
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        n = fp.stem
        for s in doc['excluded']:
            io_kind[(n, s)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                   premise=doc['premise'], dead_edges=len(doc['dead_edges']))
    for k, info in io_kind.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['io_kind'] = info
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'io_kind_unreachable'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='io_kind_unreachable',
                             targets='', route_targets='', synthetic_targets=''))

# Result-niche exclusions (relocated/nichedead.py): a Result::unwrap whose Result<Vec<_>, E> lives in
# the unwrapping function's frame tests the Vec's capacity (or pointer) cell against the Err niche;
# no path writes the niche there, so the unwrap_failed arm and what only it reaches never run.
# Premises V (RawVec grow routines store valid capacities and non-null pointers; shapes read once,
# relocated/nichedead-grow-shapes.json), P3/O, A and U; the analysis's checks against the traces
# (every traced register value in the analysed functions, no dead edge taken, executed slots kept)
# must be clean, and the evidence must name the frozen code and shape list.
result_niche = {}
if a.result_niche:
    code = fh(E / 'relocated/nichedead.py')
    shapes = fh(E / 'relocated/nichedead-grow-shapes.json')
    for fp in sorted(a.result_niche.glob('*.json')):
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        assert doc['code_sha256'] == code and doc['grow_shapes_sha256'] == shapes, fp
        assert 'checked_rows' in doc and 'reached_after' in doc, fp
        n = fp.stem
        for s in doc['excluded']:
            result_niche[(n, s)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                        code_sha256=code, grow_shapes_sha256=shapes,
                                        guards=len(doc['proven']), dead_edges=len(doc['dead_edges']))
    for k, info in result_niche.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['result_niche'] = info
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'result_niche_unreachable'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='result_niche_unreachable',
                             targets='', route_targets='', synthetic_targets=''))

# ASCII-encoder exclusions (relocated/asciienc.py): bs58's into_string unwraps String::from_utf8 on
# a range it has filled with alphabet bytes only; the alphabet each direct caller passes is checked
# to be 58 ASCII bytes in the image, so the Err arm never runs. Premise E (encoder shapes read once,
# relocated/asciienc-shapes.json) and U; the trace and reachability checks must be clean, and the
# evidence must name the frozen code, the shape list and the nichedead.py it uses.
ascii_enc = {}
if a.ascii_encoder:
    code = fh(E / 'relocated/asciienc.py')
    shapes = fh(E / 'relocated/asciienc-shapes.json')
    ndc = fh(E / 'relocated/nichedead.py')
    for fp in sorted(a.ascii_encoder.glob('*.json')):
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        assert doc['code_sha256'] == code and doc['shapes_sha256'] == shapes and doc['nichedead_sha256'] == ndc, fp
        n = fp.stem
        for s in doc['excluded']:
            ascii_enc[(n, s)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                     code_sha256=code, shapes_sha256=shapes, encoders=len(doc['proven']),
                                     dead_edges=len(doc['dead_edges']))
    for k, info in ascii_enc.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['ascii_encoder'] = info
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'ascii_encoder_unreachable'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='ascii_encoder_unreachable',
                             targets='', route_targets='', synthetic_targets=''))

# Single-char escape exclusions (relocated/escchar.py): <str as Debug> displays an escape only when its
# length is not 1, and escape_debug_ext's Char variant (start 128, end 129) has length 1, so the branch
# writing the char (end >= 129) never runs. Premise E2 (shapes read once, relocated/escchar-shapes.json)
# and U; escape_debug_ext's exit stores are checked per edge; trace and reachability checks clean.
escape_char = {}
if a.escape_char:
    code = fh(E / 'relocated/escchar.py')
    shapes = fh(E / 'relocated/escchar-shapes.json')
    ndc = fh(E / 'relocated/nichedead.py')
    for fp in sorted(a.escape_char.glob('*.json')):
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        assert doc['code_sha256'] == code and doc['shapes_sha256'] == shapes and doc['nichedead_sha256'] == ndc, fp
        n = fp.stem
        for s in doc['excluded']:
            escape_char[(n, s)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                       code_sha256=code, shapes_sha256=shapes, dead_edges=len(doc['dead_edges']))
    for k, info in escape_char.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['escape_char'] = info
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'escape_char_unreachable'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='escape_char_unreachable',
                             targets='', route_targets='', synthetic_targets=''))

# Debug-builder pretty branches (relocated/builderalt.py): outside fmtguard's spec extent every
# Formatter has default flags, so the alternate test in a Debug builder ([self+0] used as the
# Formatter) is false and the pretty-printing code behind it never runs. Premises of the
# Formatter-option class; the analysis's checks against the traces must be clean.
builder_alt = {}
if a.builder_alt:
    for fp in sorted(a.builder_alt.glob('*.json')):
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        n = fp.stem
        for s in doc['excluded']:
            builder_alt[(n, s)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                       premise=doc['premise'], dead_edges=len(doc['dead_edges']))
    for k, info in builder_alt.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['builder_alternate'] = info
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'formatter_builder_unreachable'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='formatter_builder_unreachable',
                             targets='', route_targets='', synthetic_targets=''))

# The same pretty branches on the spec extent fmtguard_g.py derives (relocated/builderalt_g.py), for
# programs whose plain fmtguard run has none. Premises of the Formatter-option class with the guarded
# reading (vtguard.py's tag-guarded result out-parameters).
builder_alt_g = {}
if a.builder_alt_g:
    for fp in sorted(a.builder_alt_g.glob('*.json')):
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        n = fp.stem
        for s in doc['excluded']:
            builder_alt_g[(n, s)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                         premise=doc['premise'], dead_edges=len(doc['dead_edges']))
    for k, info in builder_alt_g.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['builder_alternate_guarded'] = info
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'formatter_builder_guarded_unreachable'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1],
                             evidence='formatter_builder_guarded_unreachable',
                             targets='', route_targets='', synthetic_targets=''))

# Vtable-split exclusions (relocated/vtsplit.py): with the closure's vtable shapes cut where another
# referenced vtable begins (premise V, checked on every traced CALLX load through a vtable base),
# together with the Formatter-option dead edges, the site is no longer reached.
vt_split = {}
if a.vtable_split:
    for fp in sorted(a.vtable_split.glob('*.json')):
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        n = fp.stem
        for s in doc['excluded']:
            vt_split[(n, s)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                    premise=doc['premise'])
    for k, info in vt_split.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['vtable_split'] = info
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'vtable_split_unreachable'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='vtable_split_unreachable',
                             targets='', route_targets='', synthetic_targets=''))

# Abstract interpretation in the sound fallback mode (relocated/absint*.py with AIFALLBACK=1): a CALLX
# whose target is not resolved in some context explores every target of its relocated-closure
# bound (slot bound or released set, checked against all known targets) with the abstract state
# at the call. Such a run needs the bound's premises on top of the analysis's; only its
# unreachable sites count, and only when the validation passes every check except the count of
# unresolved CALLX: executed pcs and depths reached, executed targets predicted, traced values
# inside the computed sets, no unexplained stack store.
absint_fb = {}
if a.absint_fallback:
    for fp in sorted(a.absint_fallback.glob('*.json')):
        doc = json.loads(fp.read_text())
        n = doc['program']
        if doc.get('status') != 'ok' or doc.get('missed_pcs') or doc.get('missed_depths') or doc.get('missed_targets') \
                or doc.get('inconsistent') or doc.get('unexplained_stores'):
            continue
        if (doc.get('settings') or {}).get('AIFALLBACK') != '1':
            continue
        run = a.absint_fallback.parent / 'absint-fb-run' / (n + '.json')
        assert fh(run) == doc['result_sha256'], n
        code = [c for c in (E / 'relocated').glob('absint*.py') if fh(c) == doc['code_sha256']]
        assert code, (n, 'analysis code not kept')
        val = [c for c in (E / 'relocated').glob('ai_validate*.py') if fh(c) == doc['validator_sha256']]
        assert val, (n, 'validator not kept')
        for s, v in doc['bound_only_sites'].items():
            if not v['reached']:
                absint_fb[(n, int(s))] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                              result_sha256=doc['result_sha256'])
    for k, info in absint_fb.items():
        r = ledger[k]
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['abstract_interpretation_fallback'] = info
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'abstract_interpretation_fallback_unreachable'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='abstract_interpretation_fallback_unreachable',
                             targets='', route_targets='', synthetic_targets=''))

# Upward vtable release (relocated/vtup.py): a materialized vtable address releases only the methods
# at or above it (premise U, method-load offsets checked non-negative statically and the bases of
# traced vtable loads checked to be materialized addresses), with the Formatter-option dead edges.
# io::Error Debug without its Custom arm (relocated/iocustom.py): every io::Error that can reach
# <io::Error as Debug>::fmt (each materialization of its vtable or code address paired with its
# data pointer, and each direct call) is a constant whose repr tag is not Custom, so the Custom
# arm's edges are dead; reclose_up.py (premise U) then no longer reaches the sites only that arm
# leads to. Checks as rangedead.py (no trace takes a dead edge, executed slots stay reachable, no
# known target excluded). Premises: type safety, frame discipline, premise T, premise U.
io_custom = {}
if a.io_custom:
    for fp in sorted(a.io_custom.glob('*.json')):
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        n = fp.stem
        for s_ in doc['excluded']:
            io_custom[(n, s_)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                      dead_edges=doc['dead_edges'], code_sha256=fh(E / 'relocated' / 'iocustom.py'))
    for k, info in io_custom.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['io_custom'] = info
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'io_custom_unreachable'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='io_custom_unreachable',
                             targets='', route_targets='', synthetic_targets=''))

# DebugTuple's one-field empty-name comma (relocated/tuplecomma.py): finish() writes "," only when
# the tuple has exactly one field and an empty name; at every builder the empty-name flag is proven
# 0 (inlined builders: a constant byte of the owner's frame, with argument-constant pruning of
# field1_finish helpers whose every direct caller passes a non-zero name length; out-of-line
# finish: at every direct call the flag byte, written by the constructor from the constant name
# length the call site passes) or the number of field() calls since construction is not 1.
# Checks as rangedead.py. Premises: frame discipline (P3), premise O, premise U.
tuple_comma = {}
if a.tuple_comma:
    for fp in sorted(a.tuple_comma.glob('*.json')):
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        n = fp.stem
        for s_ in doc['excluded']:
            tuple_comma[(n, s_)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                        dead_edges=doc['dead_edges'], code_sha256=fh(E / 'relocated' / 'tuplecomma.py'))
    for k, info in tuple_comma.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['tuple_comma'] = info
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'tuple_comma_unreachable'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='tuple_comma_unreachable',
                             targets='', route_targets='', synthetic_targets=''))

vt_up = {}
if a.vtable_upward:
    for fp in sorted(a.vtable_upward.glob('*.json')):
        doc = json.loads(fp.read_text())
        if doc.get('skipped') or not doc.get('excluded'):
            continue
        n = fp.stem
        for s in doc['excluded']:
            vt_up[(n, s)] = dict(evidence=str(fp.resolve().relative_to(E.parent)), evidence_sha256=fh(fp),
                                 premise=doc['premise'])
    for k, info in vt_up.items():
        r = ledger[k]
        assert not r.get('observed_targets') and not r.get('synthetic_targets')
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        r['vtable_upward'] = info
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'vtable_upward_unreachable'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='vtable_upward_unreachable',
                             targets='', route_targets='', synthetic_targets=''))

# Frame-discipline routes (certify_fd.py): the worker's --assume-frame-discipline
# replay of the listed route gives the target, the same slots without the
# premise do not, and a repeat run is byte-identical. The result is conditional
# on the route and on the premise that frame-derived pointers stay in their
# frame (checked on the traces of every v0 program); it closes a still-open
# site as frame_discipline_route_target.
fd_routes, fd_unreachable_roots = {}, []
fd_ranges = {}


def fd_root_reachable(n, pc):
    # A route whose first slot the relocated closure proves unreachable never
    # runs under the same premises, so its target says nothing about the site.
    if n not in fd_ranges:
        fd_ranges[n] = json.loads((a.relocated.resolve() / (n + '.json')).read_text())['reachable_ranges']
    return any(lo <= pc < hi for lo, hi in fd_ranges[n])


for label in a.fd_routes:
    scope = json.loads((E / (label + '-scope.json')).read_text())
    assert scope['scope'] == 'conditional_on_frame_discipline_and_call_route'
    for f in sorted((E / (label + '-positive')).glob('*.json')):
        doc = json.loads(f.read_text())
        n = doc['sample']
        assert doc['worker'] == scope['worker'] and doc['elf_sha256'] == manifest[n]
        for it in doc['items']:
            if not it['certified']:
                continue
            assert it['result']['scope'] == 'conditional_on_frame_discipline_and_call_route'
            assert it['result']['target_slot'] == it['target']
            if not fd_root_reachable(n, it['root']):
                fd_unreachable_roots.append([n, it['site'], it['root'], label])
                continue
            fd_routes.setdefault((n, it['site']), dict(
                label=label, target=it['target'], root=it['root'], steps=it['steps'], worker=scope['worker'],
                output_sha256=it['output_sha256'], evidence=str(f.relative_to(E.parent))))
for k, info in fd_routes.items():
    r = ledger[k]
    if r['disposition'] == 'no_target_or_unreachable_evidence':
        r['frame_discipline_route'] = info
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'frame_discipline_route_target'
        new_rows.append(dict(program=k[0], sha256=manifest[k[0]], slot=k[1], evidence='frame_discipline_route',
                             targets='', route_targets=str(info['target']), synthetic_targets=''))

# Target bounds: a still-open site the relocated closure reaches can only call a
# released code address (under the same premises). This is a bound on the
# targets, not a proven target.
bounded = {}
if a.bounds:
    assert a.relocated, '--bounds needs --relocated'
    R = a.relocated.resolve()
    certs = {}
    slots_file = R / 'slot-bounds.json'
    slot_bounds = json.loads(slots_file.read_text()) if slots_file.exists() else dict(sites={})
    for k, r in ledger.items():
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        n = k[0]
        if n not in certs:
            path = R / (n + '.json')
            proof = json.loads(path.read_text())
            assert proof['closed']
            certs[n] = (path, proof, set(proof['unreachable_slots']), fh(path))
        path, proof, unreachable, digest = certs[n]
        assert k[1] not in unreachable
        r['relocated_target_bound'] = dict(
            premise=proof['premise'], bound_size=len(proof['released_slots']),
            bound='released_slots', evidence=str(path.relative_to(E.parent)), evidence_sha256=digest)
        sb = slot_bounds['sites'].get(n, {}).get(str(k[1]))
        if sb:
            r['relocated_target_bound'].update(
                bound='vtable_slot', bound_size=len(sb['targets']), targets=sb['targets'],
                slot_offset=sb['offset'], slot_premise=slot_bounds['premise'],
                slot_evidence=str(slots_file.relative_to(E.parent)), slot_evidence_sha256=fh(slots_file))
        r['previous_disposition'] = r['disposition']
        r['disposition'] = 'relocated_closure_target_bound'
        bounded[k] = r['relocated_target_bound']['bound_size']

def emit(name, items, fields=None):
    fields = fields or list(items[0].keys())
    with open(out / name, 'w', newline='') as f:
        w = csv.DictWriter(f, fieldnames=fields)
        w.writeheader()
        w.writerows(items)

with open(out / 'confirmed.jsonl', 'w') as f:
    for k in sorted(ledger):
        f.write(json.dumps(ledger[k], sort_keys=True) + '\n')
emit('new.csv', sorted(new_rows, key=lambda x: (x['program'], x['slot'])))
prev_remaining = list(csv.DictReader(open(base_dir / 'remaining.csv')))
# Sites without a proven target or exclusion, including those with only a bound.
still = [x for x in prev_remaining
         if ledger[x['sample'], int(x['slot'])]['disposition'] in
         ('no_target_or_unreachable_evidence', 'relocated_closure_target_bound')]
emit('remaining.csv', still, list(prev_remaining[0].keys()))
per = defaultdict(Counter)
for (n, s), r in ledger.items():
    per[n]['total'] += 1
    per[n][r['disposition']] += 1
    if (n, s) in open_sites and (n, s) in routes:
        per[n]['new_route'] += 1
    elif (n, s) in open_sites and (n, s) in runs:
        per[n]['new_synthetic'] += 1
    if r['disposition'] == 'relocated_closure_unreachable':
        per[n]['new_relocated'] += 1
emit('programs.csv', [dict(program=n, sha256=manifest[n], total=c['total'],
                            new_route=c['new_route'], new_synthetic=c['new_synthetic'],
                            new_relocated=c['new_relocated'],
                            bound_only=c['relocated_closure_target_bound'],
                            remaining=c['no_target_or_unreachable_evidence'])
                       for n, c in sorted(per.items())])
disp = Counter(r['disposition'] for r in ledger.values())
summary = dict(
    base_ledger_sha256=fh(base_dir / 'confirmed.jsonl'),
    ledger_sha256=fh(out / 'confirmed.jsonl'),
    total=len(ledger), open_before=len(open_sites),
    new_route=sum(1 for k in open_sites if k in routes),
    new_synthetic=sum(1 for k in open_sites if k in runs),
    new_synthetic_only=sum(1 for k in open_sites if k in runs and k not in routes),
    synthetic_also_route=sum(1 for k in open_sites if k in runs and k in routes),
    route_and_synthetic_targets_differ=sorted([list(k) for k in open_sites if k in runs and k in routes
                                               and {routes[k]['target']} != {w['target'] for w in runs[k]}]),
    still_open=disp['no_target_or_unreachable_evidence'],
    with_evidence=len(ledger) - disp['no_target_or_unreachable_evidence'] - disp['relocated_closure_target_bound'],
    bound_only=disp['relocated_closure_target_bound'],
    bound_sizes=bounded and dict(
        min=min(bounded.values()), median=sorted(bounded.values())[len(bounded) // 2],
        max=max(bounded.values()), sites_le_16=sum(v <= 16 for v in bounded.values())),
    dispositions=dict(disp), route_worker_sha256=sorted(workers),
    route_labels=dict(Counter(routes[k]['label'] for k in routes)),
    route_stages=dict(Counter(routes[k]['stage'] for k in routes)),
    route_programs=len({k[0] for k in routes}),
    synthetic_programs=len({k[0] for k in runs}),
    new_projected=sum(1 for k in projected if ledger[k].get('best_new_scope') == 'projected_trace_origin'),
    relocated_closure=relocated_meta and dict(
        relocated_meta,
        closes_open=disp['relocated_closure_unreachable'],
        with_scoped_targets=sum(1 for k in relocated
                                if ledger[k]['disposition'] == 'only_scoped_no_loader_disposition'),
        agrees_with_loader_unreachable=sum(1 for k in relocated if before_relocated[k] == 'loader_unreachable'),
        prior_dispositions=dict(Counter(before_relocated[k] for k in relocated)),
        programs=len({k[0] for k in relocated})),
    constant_pruning=dict(closes_open=disp['relocated_closure_constant_unreachable'], listed=len(ipcp),
                          programs=len({k[0] for k in ipcp})),
    range_pruning=dict(closes_open=disp['relocated_closure_range_unreachable'], listed=len(range_dead),
                       programs=len({k[0] for k in range_dead})),
    vtable_flow=dict(targets=disp['vtable_flow_target'], unreachable=disp['vtable_flow_unreachable'],
                     listed=len(vtflow), programs=len({k[0] for k in vtflow})),
    vtable_guard=dict(targets=disp['vtable_guard_target'], unreachable=disp['vtable_guard_unreachable'],
                      listed=len(vtguard), programs=len({k[0] for k in vtguard})),
    abstract_interpretation=dict(targets=disp['abstract_interpretation_target'],
                                 unreachable=disp['abstract_interpretation_unreachable'],
                                 typed_targets=disp['abstract_interpretation_typed_target'],
                                 typed_unreachable=disp['abstract_interpretation_typed_unreachable'],
                                 listed=len(absint), programs=len({k[0] for k in absint}),
                                 typed_programs=len({k[0] for k, v in absint.items() if v.get('typed_dispatch')})),
    abstract_interpretation_fallback=dict(unreachable=disp['abstract_interpretation_fallback_unreachable'],
                                          listed=len(absint_fb), programs=len({k[0] for k in absint_fb})),
    io_custom_pruning=dict(closes_open=disp['io_custom_unreachable'], listed=len(io_custom),
                           programs=len({k[0] for k in io_custom})),
    tuple_comma_pruning=dict(closes_open=disp['tuple_comma_unreachable'], listed=len(tuple_comma),
                             programs=len({k[0] for k in tuple_comma})),
    vtable_upward_pruning=dict(closes_open=disp['vtable_upward_unreachable'], listed=len(vt_up),
                               programs=len({k[0] for k in vt_up})),
    vtable_split_pruning=dict(closes_open=disp['vtable_split_unreachable'], listed=len(vt_split),
                              programs=len({k[0] for k in vt_split})),
    formatter_builder_pruning=dict(closes_open=disp['formatter_builder_unreachable'], listed=len(builder_alt),
                                   programs=len({k[0] for k in builder_alt})),
    formatter_builder_guarded_pruning=dict(closes_open=disp['formatter_builder_guarded_unreachable'],
                                           listed=len(builder_alt_g), programs=len({k[0] for k in builder_alt_g})),
    escape_char_pruning=dict(closes_open=disp['escape_char_unreachable'], listed=len(escape_char),
                             programs=len({k[0] for k in escape_char})),
    ascii_encoder_pruning=dict(closes_open=disp['ascii_encoder_unreachable'], listed=len(ascii_enc),
                               programs=len({k[0] for k in ascii_enc})),
    result_niche_pruning=dict(closes_open=disp['result_niche_unreachable'], listed=len(result_niche),
                              programs=len({k[0] for k in result_niche})),
    io_kind_pruning=dict(closes_open=disp['io_kind_unreachable'], listed=len(io_kind),
                         programs=len({k[0] for k in io_kind})),
    panic_message_pruning=dict(closes_open=disp['panic_message_unreachable'], listed=len(panic_msg),
                               programs=len({k[0] for k in panic_msg})),
    local_invariant_pruning=dict(closes_open=disp['local_invariant_unreachable'], listed=len(local_inv),
                                 programs=len({k[0] for k in local_inv})),
    utf8_invariant_pruning=dict(closes_open=disp['utf8_invariant_unreachable'], listed=len(utf8_dead),
                                programs=len({k[0] for k in utf8_dead})),
    formatter_option_guarded_pruning=dict(closes_open=disp['formatter_option_guarded_unreachable'], listed=len(fmt_guard_g),
                                          programs=len({k[0] for k in fmt_guard_g})),
    formatter_option_pruning=dict(closes_open=disp['formatter_option_unreachable'], listed=len(fmt_guard),
                                  programs=len({k[0] for k in fmt_guard})),
    memory_pruning=dict(closes_open=disp['relocated_closure_memory_unreachable'], listed=len(memory),
                        programs=len({k[0] for k in memory})),
    frame_discipline_routes=dict(closes_open=disp['frame_discipline_route_target'], listed=len(fd_routes),
                                 programs=len({k[0] for k in fd_routes}),
                                 dropped_unreachable_root=len({(x[0], x[1]) for x in fd_unreachable_roots} - set(fd_routes))),
    by_needed_proof=dict(Counter(x['proof_needed'] for x in still)))
(out / 'confirmed.json').write_text(json.dumps(summary, indent=1) + '\n')
print(json.dumps(summary, indent=1))
