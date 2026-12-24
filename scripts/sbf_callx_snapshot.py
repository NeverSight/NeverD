#!/usr/bin/env python3
"""Summarize an offline CALLX ledger without exporting its inputs or per-slot records."""

import argparse
import csv
import hashlib
import json
from collections import Counter
from pathlib import Path

BOUND = "relocated_closure_target_bound"
OPEN = "no_target_or_unreachable_evidence"


def summarize(root: Path) -> dict:
    final = root / "callx-memory-paths" / "final"
    summary = json.loads((final / "confirmed.json").read_bytes())
    raw = (final / "confirmed.jsonl").read_bytes()
    digest = hashlib.sha256(raw).hexdigest()
    if summary["ledger_sha256"] != digest:
        raise ValueError("confirmed.json and confirmed.jsonl describe different runs")

    programs = {}
    with (root / "callx-synthetic-exec" / "programs.tsv").open(encoding="utf-8") as stream:
        for name, _, _, _, sha in csv.reader(stream, delimiter="\t"):
            if name in programs or len(sha) != 64:
                raise ValueError(f"invalid program entry: {name}")
            programs[name] = sha

    counts = Counter()
    totals = Counter()
    bounds = Counter()
    seen = set()
    remaining = set()
    for line in raw.splitlines():
        row = json.loads(line)
        name, slot, sha = row["sample"], row["slot"], row["sha256"]
        if programs.get(name) != sha or not isinstance(slot, int) or slot < 0:
            raise ValueError(f"invalid program or slot: {name}/{slot}")
        if (sha, slot) in seen:
            raise ValueError(f"duplicate site: {name}/{slot}")
        seen.add((sha, slot))
        kind = row["disposition"]
        counts[kind] += 1
        totals[name] += 1
        if kind in (BOUND, OPEN):
            bounds[name] += 1
            remaining.add((name, sha, slot))

    with (final / "remaining.csv").open(encoding="utf-8", newline="") as stream:
        listed = [(r["sample"], r["sha256"], int(r["slot"])) for r in csv.DictReader(stream)]
    if len(listed) != len(remaining) or set(listed) != remaining:
        raise ValueError("remaining.csv is not the exact set of uncredited sites")
    result = {
        "ledger_sha256": digest,
        "total": len(seen),
        "with_evidence": len(seen) - len(remaining),
        "bound_only": counts[BOUND],
        "still_open": counts[OPEN],
        "dispositions": dict(counts),
    }
    for key, value in result.items():
        if summary[key] != value:
            raise ValueError(f"ledger mismatch: {key}")
    result["programs"] = {
        name: {"sites": totals[name], "with_evidence": totals[name] - bounds[name]}
        for name in sorted(programs)
    }
    return result


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("evidence", type=Path, help="root containing callx-memory-paths and callx-synthetic-exec")
    parser.add_argument("--check", type=Path, help="compare with a previously exported summary")
    args = parser.parse_args()
    result = summarize(args.evidence)
    if args.check:
        if result != json.loads(args.check.read_bytes()):
            parser.error(f"ledger does not match {args.check}")
        print(f"Verified {result['with_evidence']}/{result['total']} sites across {len(result['programs'])} programs")
    else:
        print(json.dumps(result, indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
