"""Compare pinned conditional CALLX decisions with trusted callx-trace receipts."""

import argparse
from collections import Counter
from dataclasses import dataclass, field
import hashlib
import json
import math
from pathlib import Path
import re

try:
    from .run_sbf_corpus import QUALIFICATION_COUNTS, callx_details
    from .sbf_corpus_common import DEFAULT_MANIFEST, LIMITS, atomic_json, load_manifest, sha256
    from .summarize_sbf_corpus import budget_view
except ImportError:
    from run_sbf_corpus import QUALIFICATION_COUNTS, callx_details
    from sbf_corpus_common import DEFAULT_MANIFEST, LIMITS, atomic_json, load_manifest, sha256
    from summarize_sbf_corpus import budget_view


def number(record, key):
    value = record.get(key)
    if type(value) is not int or value < 0:
        raise ValueError(f"invalid {key}")
    return value


def digest(record, key):
    value = record.get(key)
    if not isinstance(value, str) or not re.fullmatch("[0-9a-f]{64}", value):
        raise ValueError(f"invalid {key}")
    return value


def records(record, key):
    value = record.get(key)
    if not isinstance(value, list):
        raise ValueError(f"expected an array for {key}")
    return value


@dataclass
class Site:
    decision: str
    target: int | None
    call_outcomes: Counter = field(default_factory=Counter)
    terminal_traces: int = 0
    match_outcomes: Counter = field(default_factory=Counter)

    def result(self, slot, measured):
        if not measured:
            status = "no_trace"
        elif self.match_outcomes:
            status = "matched"
        elif self.call_outcomes:
            status = "other_only" if self.target is not None else "observed"
        else:
            status = "terminal_only" if self.terminal_traces else "not_observed"
        compared = measured and self.target is not None
        return {"slot": slot, "decision": self.decision, "status": status,
                "calls": self.call_outcomes.total(), "call_outcomes": dict(self.call_outcomes),
                "terminal_traces": self.terminal_traces,
                "matched_calls": self.match_outcomes.total() if compared else None,
                "match_outcomes": dict(self.match_outcomes) if compared else None}


@dataclass
class Image:
    sites: dict[int, Site]
    fixed_bytes: int
    streams: set[str] = field(default_factory=set)
    outcomes: Counter = field(default_factory=Counter)
    over_input_budget: int = 0


def decisions(native, details):
    if number(native, "schema") != 1 or native.get("conditional") is not True:
        raise ValueError("expected a conditional schema-1 qualification")
    sites = {}
    for row in records(native, "sites"):
        slot = number(row, "slot")
        if slot in sites:
            raise ValueError("duplicate qualification slot")
        proof = row.get("proof")
        target = number(row, "target_slot") if "target_slot" in row else None
        if not isinstance(proof, str) or not proof or (proof == "unresolved" and target is not None):
            raise ValueError("invalid qualification proof")
        if target is not None:
            decision = "conditional_target"
        else:
            decision = "unresolved" if proof == "unresolved" else "conditional_exclusion"
        sites[slot] = Site(decision, target)
    counts = Counter(site.decision for site in sites.values())
    expected = (len(sites), counts["conditional_target"], counts["conditional_exclusion"], counts["unresolved"])
    for key, count in zip(QUALIFICATION_COUNTS, expected, strict=True):
        if number(native, key) != count or number(details, key) != count:
            raise ValueError(f"qualification partition differs: {key}")
    return sites


def read_qualification(directory, asset, profile, row):
    kind = "callx-qualification"
    request = row["requests"].get(kind, {})
    details = callx_details(row, kind)
    elapsed = request.get("elapsed_seconds")
    if (row["file"] != asset["file"] or row["sha256"] != asset["sha256"]
            or row["profile"] != {**profile, "loader": asset["loader"]}):
        raise ValueError("qualification image or profile differs")
    if (not details or number(request, "exit_code") != 0 or type(elapsed) not in (float, int)
            or not math.isfinite(elapsed) or elapsed < 0):
        raise ValueError("missing or unsuccessful qualification request")
    # Only the manifest supplies a path component. Do not follow paths in a
    # saved command line, which may refer to an unrelated machine.
    path = directory / asset["name"] / "output.callx-qualification.json"
    size = number(request, "output_bytes")
    if (path.is_symlink() or path.parent.is_symlink() or not path.is_file()
            or size > LIMITS.max_output_bytes or path.stat().st_size != size):
        raise ValueError("missing or wrong-sized qualification output")
    raw = path.read_bytes()
    if hashlib.sha256(raw).hexdigest() != request["output_sha256"]:
        raise ValueError("qualification output SHA-256 differs")
    return decisions(json.loads(raw), details)


def observe(image, trace, outcome, within_input_budget):
    transitions = number(trace, "checked_pc_transitions")
    steps = number(trace, "steps")
    if steps != transitions + 1:
        raise ValueError("incomplete PC transition count")
    # checkRegisterTrace charges the ELF, program ID, hex digest, then
    # r0..r10, PC and an instruction (all u64) for every complete row.
    oversized = image.fixed_bytes + steps * (12 * 8 + 8) > LIMITS.max_file_bytes
    image.over_input_budget += oversized
    include = not (within_input_budget and oversized)
    # Validate even excluded receipts. Never count a prefix of a stream.
    seen, first_steps = set(), set()
    calls = 0
    for edge in records(trace, "observed_edges"):
        slot, target = number(edge, "callx_slot"), number(edge, "target_slot")
        number(edge, "register")
        first, count = number(edge, "first_step"), number(edge, "occurrences")
        calls += count
        if slot not in image.sites:
            raise ValueError("edge outside CALLX inventory")
        if (slot, target) in seen or first in first_steps:
            raise ValueError("duplicate edge or first step")
        if not count or first + count > transitions or calls > transitions:
            raise ValueError("edge outside checked PC transitions")
        seen.add((slot, target))
        first_steps.add(first)
        if include:
            site = image.sites[slot]
            site.call_outcomes[outcome] += count
            if target == site.target:
                site.match_outcomes[outcome] += count
    if "terminal_callx_slot" in trace:
        slot = number(trace, "terminal_callx_slot")
        if slot not in image.sites:
            raise ValueError("terminal CALLX outside inventory")
        if include:
            image.sites[slot].terminal_traces += 1
    if include:
        image.outcomes[outcome] += 1


def read_traces(path, images, within_input_budget):
    """Each line is one native receipt, optionally paired with its own outcome."""
    if path.stat().st_size > LIMITS.max_output_bytes:
        raise ValueError("trace ledger exceeds byte budget")
    checksum = hashlib.sha256()
    with path.open("rb") as stream:
        for line, raw in enumerate(iter(lambda: stream.readline(LIMITS.max_report_bytes + 1), b""), 1):
            if len(raw) > LIMITS.max_report_bytes:
                raise ValueError(f"trace receipt {line} exceeds byte budget")
            checksum.update(raw)
            try:
                record = json.loads(raw)
                if "outcome" in record and "trace" not in record:
                    raise ValueError("execution outcome must accompany a separate trace receipt")
                trace = record.get("trace", record)
                outcome = record.get("outcome", "unknown")
                if outcome not in ("success", "error", "unknown"):
                    raise ValueError("invalid execution outcome")
                if number(trace, "schema") != 1 or trace["scope"] != "observed_in_trace":
                    raise ValueError("expected schema-1 callx-trace receipt")
                key = (trace["program_id"], digest(trace, "executable_sha256"))
                if key not in images:
                    raise ValueError("program ID or executable SHA-256 differs")
                image = images[key]
                registers = digest(trace, "registers_sha256")
                digest(trace, "instructions_sha256")
                if registers in image.streams:
                    raise ValueError("duplicate register stream")
                observe(image, trace, outcome, within_input_budget)
                image.streams.add(registers)
            except (KeyError, TypeError, ValueError, AttributeError) as error:
                raise ValueError(f"trace receipt {line}: {error}") from error
    return checksum.hexdigest()


def summary(rows, outcomes, over_input_budget):
    counts = Counter(r["decision"] for r in rows)
    selected = [r for r in rows if r["decision"] == "conditional_target"]
    compared = [r for r in selected if r["matched_calls"] is not None]
    known = any("success" in r["call_outcomes"] or "error" in r["call_outcomes"] for r in compared)
    return {"traces": outcomes.total(), "trace_outcomes": dict(outcomes),
            "over_input_budget_traces": over_input_budget,
            "site_count": len(rows), "conditional_targets": len(selected),
            "conditional_exclusions": counts["conditional_exclusion"], "unresolved": counts["unresolved"],
            "selected_sites": dict(Counter(r["status"] for r in selected)),
            "sites_with_edge": sum(r["calls"] > 0 for r in rows),
            "calls": sum(r["calls"] for r in rows),
            "matched_calls": sum(r["matched_calls"] for r in compared) if compared else None,
            "sites_with_unknown_matches": sum("unknown" in r["match_outcomes"] for r in compared),
            "selected_sites_on_success": sum("success" in r["call_outcomes"] for r in compared) if known else None,
            "sites_matched_on_success": sum("success" in r["match_outcomes"] for r in compared) if known else None}


def compare_observations(manifest_path, report_path, traces_path, *, within_input_budget=False):
    manifest = load_manifest(manifest_path)
    assets = manifest["artifacts"]
    if report_path.stat().st_size > LIMITS.max_output_bytes:
        raise ValueError("qualification report exceeds byte budget")
    raw = report_path.read_bytes()
    report = json.loads(raw)
    identity = report["identity"]
    worker = digest(identity, "worker_sha256")
    if (identity["manifest_sha256"] != sha256(manifest_path)
            or number(identity, "expected_artifacts") != len(assets) or len(records(report, "artifacts")) != len(assets)):
        raise ValueError("qualification manifest or inventory differs")
    timeout = identity["budgets"]["timeout_seconds_per_request"]
    if type(timeout) not in (int, float) or not math.isfinite(timeout) or timeout <= 0:
        raise ValueError("invalid qualification deadline")
    rows = {row["name"]: row for row in budget_view(report)["artifacts"]}
    images = {}
    for asset in assets:
        name = asset["name"]
        if name not in rows or not isinstance(asset.get("program_id"), str) or not asset["program_id"]:
            raise ValueError(f"{name}: missing qualification or manifest program ID")
        try:
            sites = read_qualification(report_path.parent, asset, manifest["profile"], rows[name])
        except (KeyError, TypeError, ValueError, AttributeError) as error:
            raise ValueError(f"{name}: {error}") from error
        fixed_bytes = asset["size"] + len(asset["program_id"].encode()) + len(asset["sha256"])
        images[asset["program_id"], asset["sha256"]] = Image(sites, fixed_bytes)
    trace_hash = read_traces(traces_path, images, within_input_budget)
    artifacts, combined, totals = [], [], Counter()
    for asset in assets:
        image = images[asset["program_id"], asset["sha256"]]
        results = [s.result(slot, bool(image.outcomes)) for slot, s in image.sites.items()]
        artifacts.append({"name": asset["name"], "sha256": asset["sha256"],
                          "summary": summary(results, image.outcomes, image.over_input_budget), "sites": results})
        combined.extend(results)
        totals.update(image.outcomes)
    return {"schema": 1, "scope": "recorded_callx_comparison",
            "trace_input_limit_bytes": LIMITS.max_file_bytes, "within_input_budget": within_input_budget,
            "manifest_sha256": identity["manifest_sha256"], "worker_sha256": worker,
            "qualification_sha256": hashlib.sha256(raw).hexdigest(), "traces_sha256": trace_hash,
            "summary": summary(combined, totals, sum(i.over_input_budget for i in images.values())),
            "artifacts": artifacts}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--qualification", required=True, type=Path, help="retained corpus report.json")
    parser.add_argument("--traces", required=True, type=Path, help="one trusted callx-trace receipt per line")
    parser.add_argument("--within-input-budget", action="store_true",
                        help="count only full traces that fit the corpus worker input budget")
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    if args.output.exists():
        parser.error("choose a new output file")
    try:
        result = compare_observations(args.manifest, args.qualification, args.traces,
                                      within_input_budget=args.within_input_budget)
        atomic_json(args.output, result)
    except (OSError, KeyError, ValueError, TypeError, AttributeError) as error:
        parser.error(str(error))
    print(json.dumps(result["summary"], indent=2))


if __name__ == "__main__":
    main()
