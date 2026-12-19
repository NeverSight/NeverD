from assertions import *
a=inspect()
s=rd(out/'confirmed.json')
id=s['identity']
b=rd(run/'audit.json')
cmd=(v/'pr.md').read_text().split('~~~sh\n',1)[1].split('~~~',1)[0]
errors='; '.join(f"{t['sample']} {t['mode']} {t['kind']} {t['status']} ({t['seconds']:.3f}s)" for t in b['failed'])
note=f"""## Why

An unknown register compared with a constant stayed unknown even on a path that requires both operands to be equal. A path could name an exact guest address and the replay still returned no target.

## Change

- In the replay shared by `callx-path` and `callx-route`, bind the unknown operand on a taken 64-bit JEQ or the fallthrough of a 64-bit JNE. Reuse the decoded operand and normalized immediate.
- No inference from a narrow comparison, indistinguishable successor slots, or inequality. Calls and writes still clobber the usual facts. No changes to the context solver, entry closure, limits, or dynamic fallback.
- Two regression cases failed before the fix and pass after it. They exercise both register orders, both edge directions, a zero-offset branch, JEQ32, immediate arithmetic, unknown inputs and a normal-return clobber.

## Verification

- Release: 477/477 targeted CTests, 43/43 Python tests, 10 synthetic CLI cases covering both path scopes, documentation and whitespace checks passed. Candidate `{id['head']}`, worker SHA-256 `{id['worker_sha256']}`.
- 72 pinned images; {a['passed']}/288 requests succeeded, {s['common_identical']} comparable outputs byte-identical to the previous batch. Nonpasses: {errors or 'none'}. No backfilling.
- Default: {s['stats']['default']['with_target']:,}/7,574. Conditional: {s['stats']['conditional']['with_target']:,}/7,574. Both loader-entry queries excluded the same 70 sites; separate stronger assumptions remain separate.
- The accompanying local search verified {a['proved']} additional scoped paths with independent operand replay and removal controls, **not** new unconditional targets. {s['static_proofs']['equality']} of these needed the equality refinement in the independent replay. Previously recorded observations: 1,073 distinct sites, no new traces. {a['still_open']:,} sites still lack a qualified target or entry exclusion. One historical offline solver replay timed out at 5 s; it passed in isolation with unchanged formula and deadline, followed by the original worker checks. No binary, trace or local result is included in the patch.

~~~sh
{cmd.strip()}
~~~
"""
assert 'python3 -B scripts/build.py' in note
(d/'pr.md').write_text(note)
