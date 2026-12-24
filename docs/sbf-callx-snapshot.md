# SBF CALLX: the 7,538-site evidence snapshot

The frozen Solana DEX ledger credits **7,538 of 7,574 CALLX sites (99.52%)**.
It leaves **36 sites in 19 programs** with conditional target bounds only.
This is a count of sites with evidence, not a claim that the default decoder
resolved 99.52% of calls. It includes conditional exclusions and evidence
about a particular route or input. The [aggregate](sbf-callx-7538.json)
records every disposition and all 72 programs, including `scorch` (no CALLX).

| Snapshot | Credited | Bound only |
| --- | ---: | ---: |
| [Earlier evidence report](../scripts/sbf_callx_evidence/callx-memory-paths/REPORT.md) | 7,017 | 557 |
| Frozen ledger | 7,538 | 36 |

The difference is 521 sites. The frozen ledger has 730 sites credited to
entry-based abstract interpretation: 514 conditional exclusions and
216 conditional singleton targets. These totals include the earlier
interpreter; 471 of the 730 were credited to offline native runs. They
are not all new relative to the earlier report. Across all classes 1,988
dispositions are exclusions, including 91 loader exclusions. Two distinct
entry addresses remain distinct even if their code is identical.

A [separate conditional supplement](sbf-callx-conditional-supplement.md)
accounts for the 36 remaining keys. It neither changes this snapshot nor
revalidates the historical analyses below. For a new run from the images
alone, see [native conditional qualification](sbf-callx-qualification.md).
That query recomputes all sites; it does not load this ledger.

## Keep the measurements separate

- The original-budget worker run measured 1,491/7,574 sites with target
  evidence in default mode. Conditional mode measured 1,416/7,445 in the
  71 programs that completed, or 1,416/7,574 against the fixed denominator.
  The default count for the same 71 was 1,460/7,445. The conditional
  `lifinity-v1` context request timed out after 60.375 seconds. Of 432
  requests, 431 passed. No prior result fills the timeout.
- Execution from an entry was observed for 1,178 sites across the combined
  replay and offline input sets. That count overlaps other evidence; do
  not add it to static counts. The snapshot does not represent live trades.
- This is a **historical ledger**, not a new validation of all archived
  analyses against later traces. Additional traces exposed missing
  call-depth records in the original OpenBook v2, Meteora DAMM v1 and
  Meteora DBC analyses, and register-value discrepancies in Meteora DBC.
  Those results require revalidation before use with the expanded inputs.
  Later analyses and their assumptions must be reported separately.

## Verify the accounting

With the matching private evidence tree (the directory containing
`callx-memory-paths` and `callx-synthetic-exec`), run from the repository root:

```sh
python3 scripts/sbf_callx_snapshot.py "$SBF_CALLX_EVIDENCE" --check docs/sbf-callx-7538.json
```

The script checks the ledger digest against the run summary, verifies
program hashes and unique (image hash, instruction slot) keys, counts
dispositions and reconciles the exact uncredited set with `remaining.csv`.
Without `--check` it prints a new aggregate. It does not validate a
proof or replay a trace. The repository contains neither the source ledger
nor the captured programs, register values, credentials or local paths.
