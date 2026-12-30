"""Compare pinned conditional CALLX decisions with trusted callx-trace receipts."""

import argparse
from collections import Counter
import copy
from dataclasses import dataclass, field
import hashlib
import json
import math
from pathlib import Path
import re
import struct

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


# LiteSVM: eleven little-endian register words followed by the slot PC.
REGISTER_ROW = struct.Struct("<88xQ")


def read_registers(directory, trace):
    # checkRegisterTrace already checked the entry, encodings, wide slots
    # and successors. Only read the very same bytes it authenticated.
    checksum = trace["registers_sha256"]
    path = directory / (checksum[:16] + ".regs")
    size = trace["steps"] * REGISTER_ROW.size
    if path.is_symlink() or not path.is_file() or path.stat().st_size != size:
        raise ValueError(f"missing or wrong-sized register stream: {path.name}")
    with path.open("rb") as stream:
        raw = stream.read(size + 1)
    if len(raw) != size or hashlib.sha256(raw).hexdigest() != checksum:
        raise ValueError(f"register stream SHA-256 differs: {path.name}")
    return raw


@dataclass
class EntryCoverage:
    slots: int
    logical: int
    observed: int = 0
    successful: int = 0

    @classmethod
    def from_decode(cls, row, size):
        stage = row["requests"]["callx-qualification"]["stages"]["decode"]
        layout = stage["details"]["coverage"]
        slots = number(layout, "decoded_slots")
        logical = number(layout, "logical_instructions")
        if (stage["state"] != "passed" or slots != number(layout, "expected_slots")
                or number(layout, "invalid_slots") or logical + number(layout, "continuation_slots") != slots
                or slots * 8 > size):
            raise ValueError("incomplete instruction coverage layout")
        return cls(slots, logical)

    def add(self, raw, outcome):
        bits = bytearray((self.slots + 7) // 8)
        for (pc,) in REGISTER_ROW.iter_unpack(raw):
            if pc >= self.slots:
                raise ValueError("recorded PC outside decoded slots")
            bits[pc // 8] |= 1 << (pc % 8)
        entered = int.from_bytes(bits, "little")
        self.observed |= entered
        if outcome == "success":
            self.successful |= entered


def difference(pairs, select, cardinality):
    """Compare position bitmaps or sets of matching sites, scoped to each image."""
    if not pairs:
        return None
    shared = added = baseline_only = 0
    for before, after in pairs:
        left, right = select(before), select(after)
        common = cardinality(left & right)
        shared += common
        added += cardinality(right) - common
        baseline_only += cardinality(left) - common
    return {"shared": shared, "added": added, "baseline_only": baseline_only,
            "union": shared + added + baseline_only}


def entry_summary(images, baseline):
    measured = [image for image in images if image.outcomes]
    known = [image for image in measured if image.has_outcome()]
    result = {
        "logical_instructions": sum(i.coverage.logical for i in images),
        "measured_images": len(measured), "measured_logical_instructions": sum(i.coverage.logical for i in measured),
        "images_with_outcomes": len(known), "logical_instructions_with_outcomes": sum(i.coverage.logical for i in known),
        "observed": sum(i.coverage.observed.bit_count() for i in measured) if measured else None,
        "observed_on_success": sum(i.coverage.successful.bit_count() for i in known) if known else None}
    if baseline is not None:
        # A program missing from one run has no comparable measurement, not
        # an empty set. Compare before adding counts across distinct images.
        pairs = [(a, b) for a, b in zip(baseline, images, strict=True) if a.outcomes and b.outcomes]
        labeled = [(a, b) for a, b in pairs if a.has_outcome() and b.has_outcome()]
        result["vs_baseline"] = {
            "baseline_traces": sum(i.outcomes.total() for i in baseline),
            "baseline_over_input_budget_traces": sum(i.over_input_budget for i in baseline),
            "measured_images": len(pairs), "images_with_outcomes": len(labeled),
            "logical_instructions": sum(a.coverage.logical for a, _ in pairs),
            "logical_instructions_with_outcomes": sum(a.coverage.logical for a, _ in labeled),
            "observed": difference(pairs, lambda image: image.coverage.observed, int.bit_count),
            "observed_on_success": difference(labeled, lambda image: image.coverage.successful, int.bit_count),
            "matched_sites": difference(pairs, Image.matched_sites, len)}
    return result


@dataclass
class Image:
    sites: dict[int, Site]
    fixed_bytes: int
    coverage: EntryCoverage | None = None
    streams: dict[str, str | None] = field(default_factory=dict)
    outcomes: Counter = field(default_factory=Counter)
    over_input_budget: int = 0

    def has_outcome(self):
        return "success" in self.outcomes or "error" in self.outcomes

    def matched_sites(self):
        return {slot for slot, site in self.sites.items() if site.match_outcomes}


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


def observe(image, trace, outcome, within_input_budget, registers_dir):
    transitions = number(trace, "checked_pc_transitions")
    steps = number(trace, "steps")
    if steps != transitions + 1:
        raise ValueError("incomplete PC transition count")
    # checkRegisterTrace charges the ELF, program ID, hex digest, then
    # r0..r10, PC and an instruction (all u64) for every complete row.
    oversized = image.fixed_bytes + steps * (REGISTER_ROW.size + 8) > LIMITS.max_file_bytes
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
        if registers_dir is not None:
            if oversized:
                raise ValueError("full trace exceeds input budget; use --within-input-budget")
            image.coverage.add(read_registers(registers_dir, trace), outcome)
        image.outcomes[outcome] += 1


def read_traces(path, images, within_input_budget, registers_dir, *, baseline=None, save_bindings=False):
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
                instructions = digest(trace, "instructions_sha256")
                if registers in image.streams:
                    raise ValueError("duplicate register stream")
                if baseline is not None and baseline[key].streams.get(registers, instructions) != instructions:
                    raise ValueError("instruction digest differs for the same register stream")
                observe(image, trace, outcome, within_input_budget, registers_dir)
                image.streams[registers] = instructions if save_bindings else None
            except (KeyError, TypeError, ValueError, AttributeError) as error:
                location = f"{path.name}: " if registers_dir is not None else ""
                raise ValueError(f"{location}trace receipt {line}: {error}") from error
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


def compare_observations(manifest_path, report_path, traces_path, *, within_input_budget=False,
                         registers_dir=None, baseline_traces=None):
    if baseline_traces is not None and registers_dir is None:
        raise ValueError("--baseline-traces requires --registers-dir")
    manifest = load_manifest(manifest_path)
    assets = manifest["artifacts"]
    if report_path.stat().st_size > LIMITS.max_output_bytes:
        raise ValueError("qualification report exceeds byte budget")
    raw = report_path.read_bytes()
    qualification_hash = hashlib.sha256(raw).hexdigest()
    report = json.loads(raw)
    del raw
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
            coverage = EntryCoverage.from_decode(rows[name], asset["size"]) if registers_dir is not None else None
        except (KeyError, TypeError, ValueError, AttributeError) as error:
            raise ValueError(f"{name}: {error}") from error
        fixed_bytes = asset["size"] + len(asset["program_id"].encode()) + len(asset["sha256"])
        images[asset["program_id"], asset["sha256"]] = Image(sites, fixed_bytes, coverage)
    del rows, report
    baseline = None
    if baseline_traces is not None:
        # Start both ledgers with the same unpopulated, manifest-ordered
        # inventory. Do not fold older calls into the current site's counts.
        baseline = copy.deepcopy(images)
        before_hash = read_traces(baseline_traces, baseline, within_input_budget, registers_dir, save_bindings=True)
    trace_hash = read_traces(traces_path, images, within_input_budget, registers_dir, baseline=baseline)
    artifacts, combined, totals = [], [], Counter()
    for asset in assets:
        key = asset["program_id"], asset["sha256"]
        image = images[key]
        results = [s.result(slot, bool(image.outcomes)) for slot, s in image.sites.items()]
        totals_for_image = summary(results, image.outcomes, image.over_input_budget)
        if registers_dir is not None:
            previous = baseline[key] if baseline is not None else None
            # The layout counts logical instructions, not both words of a
            # wide instruction. Neither ledger nor their union may exceed it.
            union = image.coverage.observed | (previous.coverage.observed if previous else 0)
            if union.bit_count() > image.coverage.logical:
                raise ValueError(f"{asset['name']}: more observed positions than logical instructions")
            totals_for_image["entry_coverage"] = entry_summary([image], [previous] if previous else None)
        artifacts.append({"name": asset["name"], "sha256": asset["sha256"], "summary": totals_for_image,
                          "sites": results})
        combined.extend(results)
        totals.update(image.outcomes)
    report_summary = summary(combined, totals, sum(i.over_input_budget for i in images.values()))
    if registers_dir is not None:
        report_summary["entry_coverage"] = entry_summary(images.values(), baseline.values() if baseline else None)
    result = {"schema": 1, "scope": "recorded_callx_comparison",
              "trace_input_limit_bytes": LIMITS.max_file_bytes, "within_input_budget": within_input_budget,
              "manifest_sha256": identity["manifest_sha256"], "worker_sha256": worker,
              "qualification_sha256": qualification_hash, "traces_sha256": trace_hash,
              "summary": report_summary, "artifacts": artifacts}
    if baseline is not None:
        result["baseline_traces_sha256"] = before_hash
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--qualification", required=True, type=Path, help="retained corpus report.json")
    parser.add_argument("--traces", required=True, type=Path, help="one trusted callx-trace receipt per line")
    parser.add_argument("--registers-dir", type=Path,
                        help="count positions from matching LiteSVM .regs; oversized inputs must be filtered")
    parser.add_argument("--baseline-traces", type=Path,
                        help="compare paired images with an earlier ledger (requires --registers-dir)")
    parser.add_argument("--within-input-budget", action="store_true",
                        help="in both ledgers count only full traces that fit the corpus worker input budget")
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    if args.output.exists():
        parser.error("choose a new output file")
    try:
        result = compare_observations(args.manifest, args.qualification, args.traces,
                                      within_input_budget=args.within_input_budget,
                                      registers_dir=args.registers_dir, baseline_traces=args.baseline_traces)
        atomic_json(args.output, result)
    except (OSError, KeyError, ValueError, TypeError, AttributeError) as error:
        parser.error(str(error))
    print(json.dumps(result["summary"], indent=2))


if __name__ == "__main__":
    main()
