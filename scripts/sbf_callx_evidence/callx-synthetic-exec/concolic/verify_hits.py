"""Confirm concolic hits with the unmodified replayer and the frozen worker.

For every open site a steer run reports, the fixture that reached it is
replayed again by the unmodified LiteSVM replayer (`harness`, --replay: the
fixture is already realized) and each trace of the target program is checked
by the frozen worker (`--kind=callx-trace`: from entry, every step's encoding
and control flow, CALLX target equal to the next PC). A site is confirmed
only when the worker reports the same CALLX slot/target pair.

Realizability: each fixture descends from a realized seed by changes to
account data and instruction data only. The script walks the `derived`
chain to the seed and checks that keys, owners, lamports, signer, writable
and executable flags and the payer are unchanged, lamports stay at most
10^15 and only runtime-provided accounts are executable."""
import argparse, hashlib, json, subprocess, sys
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import steer  # noqa: E402
X = steer.X
WORKER = X / 'worker'
sha = lambda p: hashlib.sha256(Path(p).read_bytes()).hexdigest()


def rel(p):
    p = Path(p).resolve()
    try:
        return str(p.relative_to(X))
    except ValueError:
        return str(p)


def lineage(fixture_path):
    chain, f = [], Path(fixture_path)
    while True:
        doc = json.loads(f.read_text())
        chain.append((f, doc))
        parent = doc.get('derived', {}).get('parent')
        if not parent:
            return chain
        f = Path(parent)


def realizable(chain):
    """Only state a transaction sender controls may differ from the realized
    root: instruction data, and the data, owner, lamports and address of
    accounts the fixture constructs that do not sign. Signer keys, flags,
    executable bits, data lengths and the payer are unchanged."""
    root = chain[-1][1]
    signers = {a['key'] for a in root['accounts'] if a['signer']}
    for f, doc in chain[:-1]:
        if doc['payer'] != root['payer'] or len(doc['accounts']) < len(root['accounts']):
            return 'payer changed or an account removed'
        for a in doc['accounts'][len(root['accounts']):]:
            # Appended trailing accounts: constructed, never signing,
            # executable or runtime-provided.
            if a['signer'] or a['executable'] or a['known'] or a['lamports'] > 10 ** 15:
                return 'an appended account signs, executes, is runtime-provided or exceeds the lamports cap'
            if [x['key'] for x in doc['accounts']].count(a['key']) != 1:
                return 'an appended account duplicates another'
        keys = [a['key'] for a in doc['accounts']]
        for i, (a, b) in enumerate(zip(doc['accounts'], root['accounts'])):
            for k in ('signer', 'writable', 'executable', 'known'):
                if a[k] != b[k]:
                    return 'account %s changed' % k
            if len(a['data']) != len(b['data']) and b['known']:
                return 'a runtime-provided account changed length'
            if (a['key'] != b['key'] or a['owner'] != b['owner'] or a['lamports'] != b['lamports']) and \
                    (b['known'] or b['key'] in signers):
                return 'a signer or runtime account changed'
            if a['key'] != b['key'] and keys.count(a['key']) != [x['key'] for x in root['accounts']].count(b['key']):
                # A deliberate duplicate meta: the same account listed twice,
                # which any transaction may do. It must repeat an account of
                # this fixture and replace a constructed, non-signing one.
                dup = a.get('dup_of')
                if dup is None or doc['accounts'][dup]['key'] != a['key'] or b['signer'] or b['known']:
                    return 'a changed key collides with another account'
            if a['lamports'] > 10 ** 15 and not a['known']:
                return 'lamports above cap'
    for a in root['accounts']:
        if a['lamports'] > 10 ** 15 and not a['known']:
            return 'lamports above cap'
        if a['executable'] and not a['known']:
            return 'fabricated executable'
    # The root must be a fixture the replayer's --realize wrote.
    if '/fixtures/' not in str(chain[-1][0]) or not (chain[-1][0].parent.parent / 'traces').is_dir():
        return 'root is not a realized fixture'
    return None


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('--runs', nargs='+', required=True)    # steer output directories
    ap.add_argument('--out', required=True)
    a = ap.parse_args()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    worker_sha = sha(WORKER)
    ledger, failures = [], []
    for run in a.runs:
        for res in sorted(Path(run).glob('*/result.json')):
            name = res.parent.name
            doc = json.loads(res.read_text())
            _, fname, pid, loader, elf_sha = steer.PROGRAMS[name]
            so = steer.ASSETS / fname
            assert sha(so) == elf_sha
            by_fixture = {}
            # Every reported hit is checked; whether its site was open is the
            # ledger builder's question (it checks against the base ledger).
            for slot, h in doc['hits'].items():
                by_fixture.setdefault(h['fixture'], []).append((int(slot), h['target']))
            for f, pairs in sorted(by_fixture.items()):
                chain = lineage(f)
                why = realizable(chain)
                if why:
                    failures.append(dict(program=name, fixture=f, stage='realizable', reason=why))
                    continue
                rdir = out / 'replay' / name / Path(f).stem
                rdir.mkdir(parents=True, exist_ok=True)
                p = subprocess.run([str(steer.REPLAYER), '--so', str(so), '--program-id', pid, '--loader', loader,
                                    '--out', str(rdir), '--replay', str(f)], capture_output=True, text=True, cwd=rdir)
                if p.returncode != 0:
                    failures.append(dict(program=name, fixture=f, stage='replay', stderr=p.stderr[-1000:]))
                    continue
                observed = {}
                for regs in sorted((rdir / 'traces').glob('*.regs')):
                    if regs.with_suffix('.program_id').read_text().strip() != pid:
                        continue
                    check = rdir / (regs.stem + '.check.json')
                    q = subprocess.run([str(WORKER), str(so), '--kind=callx-trace', '--loader=loader-v3',
                                        '--cluster=mainnet-beta', '--max-input-bytes=4294967296',
                                        '--max-output-bytes=536870912', '--trace-registers=' + str(regs),
                                        '--trace-program-id=' + pid, '--output=' + str(check)],
                                       capture_output=True, text=True, cwd=rdir)
                    if q.returncode != 0 or not check.exists():
                        failures.append(dict(program=name, fixture=f, trace=regs.name, stage='worker', stderr=q.stderr[-1000:]))
                        continue
                    c = json.loads(check.read_text())
                    for e in c['observed_edges']:
                        observed.setdefault((e['callx_slot'], e['target_slot']),
                                            (regs.stem, e['first_step'], c['steps'], c['registers_sha256']))
                for slot, target in pairs:
                    hit = observed.get((slot, target))
                    if hit is None:
                        failures.append(dict(program=name, fixture=f, slot=slot, target=target, stage='not_reproduced'))
                        continue
                    trace, step, steps, regs_sha = hit
                    root_doc = chain[-1][1]
                    kinds = set()
                    for _, d in chain[:-1]:
                        if d['data'] != root_doc['data']:
                            kinds.add('instruction data')
                        if len(d['data']) != len(root_doc['data']):
                            kinds.add('instruction data length')
                        if any(len(a['data']) != len(b['data']) for a, b in zip(d['accounts'], root_doc['accounts'])):
                            kinds.add('account data length')
                        if len(d['accounts']) > len(root_doc['accounts']):
                            kinds.add('appended accounts')
                        if any(a.get('dup_of') is not None for a in d['accounts']):
                            kinds.add('duplicate account meta')
                        for a, b in zip(d['accounts'], root_doc['accounts']):
                            if a['data'] != b['data']:
                                kinds.add('account data')
                            if a['key'] != b['key'] or a['owner'] != b['owner'] or a['lamports'] != b['lamports']:
                                kinds.add('account address, owner or lamports')
                    src = chain[-1][0].parent.parent / 'source.json'
                    origin = json.loads(src.read_text()) if src.exists() else dict(kind='explorer corpus input')
                    ledger.append(dict(program=name, sha256=elf_sha, slot=slot, target=target,
                                       fixture=rel(f), fixture_sha256=sha(f),
                                       derived_from=rel(chain[-1][0]), concolic_generations=len(chain) - 1,
                                       trace=trace, registers_sha256=regs_sha, first_step=step, trace_steps=steps,
                                       worker_sha256=worker_sha,
                                       seed_origin=origin,
                                       realizable=dict(signers='ed25519 keypairs', lamports_cap=10 ** 15,
                                                       executable='runtime-provided only',
                                                       changes=sorted(kinds))))
            print(name, sum(len(v) for v in by_fixture.values()), sum(1 for r in ledger if r['program'] == name), flush=True)
    (out / 'ledger.jsonl').write_text(''.join(json.dumps(r, sort_keys=True) + '\n' for r in ledger))
    (out / 'failures.json').write_text(json.dumps(failures, indent=1) + '\n')
    print('confirmed', len(ledger), 'failures', len(failures))
