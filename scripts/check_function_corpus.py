#!/usr/bin/env python3
"""Compare trusted reference and SDK C on fixed, privately held test vectors."""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys

if __package__:
    from . import function_corpus as fc, function_corpus_candidate as candidate
    from . import function_corpus_verifier as verifier
    from .function_corpus_source import SIGNATURE, integer
else:
    import function_corpus as fc
    import function_corpus_candidate as candidate
    import function_corpus_verifier as verifier
    from function_corpus_source import SIGNATURE, integer

PROFILES = ("asm", "asm_ir")


def indexed(rows, population):
    result = {}
    for row in rows:
        key = row["instance_id"]
        fc.require(key in population, f"foreign instance: {key}")
        fc.require(key not in result, f"duplicate instance: {key}")
        result[key] = row
    return result


def load_views(root, inputs_sha256, population):
    manifest = fc.verify_stage(root, "views")
    fc.require(manifest["inputs_sha256"] == inputs_sha256, "views and inputs come from different runs")
    # Instruction occurrences, anchored IR and CFGs can dwarf the C pair.
    # Verify the full seal above but retain only what P2 consumes.
    fields = ("instance_id", "instructions", "highc", "llvmc", *PROFILES)
    rows = ({k: row[k] for k in fields if k in row} for row in fc.iter_rows(root / "views.jsonl"))
    return indexed(rows, population)


def body_alignment(row, instructions):
    """Compare P1 with P0 only here: never disclose private boundaries to the SDK."""
    if not instructions:
        return "missing"
    cursor = row["entry"]
    digest = sha256()
    for item in instructions:
        try:
            address = int(item["addr"], 16)
            data = bytes.fromhex(item["bytes"])
            size = item["size"]
        except (TypeError, ValueError, KeyError):
            return "invalid_instruction"
        if type(size) is not int or not data or len(data) != size:
            return "invalid_instruction"
        if address != cursor or address + size > row["end"]:
            return "range_mismatch"
        cursor += size
        digest.update(data)
    if cursor != row["end"]:
        return "range_mismatch"
    return "match" if digest.hexdigest() == row["body_sha256"] else "bytes_mismatch"


def eligible(view, results, duplicate):
    if (duplicate or results["reference"]["status"] != "match"
            or ("instrumented" in results and results["instrumented"]["status"] != "match")):
        return []
    return [p for p in PROFILES if isinstance(view.get(p), str) and view[p].strip()]


def summary(reports):
    """A failed or omitted view must not change the original task denominator."""
    routes = {}
    for name in reports[0]["results"]:
        groups = defaultdict(list)
        totals, outcomes = Counter(), Counter()
        for row in reports:
            result = row["results"][name]
            groups[row["group_id"]].append(result["status"] == "match")
            outcomes[result["status"]] += 1
            for field in ("compiled", "checked", "total"):
                totals[field] += result.get(field, 0)
        rate = sum(sum(g) / len(g) for g in groups.values()) / len(groups)
        routes[name] = dict(instances=len(reports), groups=len(groups), status=dict(outcomes),
                            group_pass_rate=rate, **totals)
    return {"routes": routes, "body_alignment": dict(Counter(r["body_alignment"] for r in reports)),
            "eligible": dict(Counter(p for r in reports for p in r["eligible"]))}


def check_one(row, corpus, view, tools, isolated, submission, instrument):
    key = row["instance_id"]
    private = corpus / "truth"
    truth = fc.load(private / (key + ".json"))
    elf = private / (row["build_id"] + ".elf")
    vectors = truth["vectors"]
    contract = row.get("contract")
    fc.require(contract == truth.get("contract"), "inconsistent truth and corpus signatures")
    if contract is not None:
        fc.require(truth["reference"].startswith(integer.signature(contract) + " {"),
                   "reference does not match its signature")
    alignment = body_alignment(row, view.get("instructions"))
    total = sum(map(len, vectors.values()))
    results = {}
    sources = {"reference": truth["reference"], "highc": view.get("highc"), "llvmc": view.get("llvmc")}
    if instrument:
        sources["instrumented"] = truth["reference"]
    if isolated:
        sources["candidate"] = submission.get("expression")
    for name, source in sources.items():
        if not isinstance(source, str) or not source.strip():
            reason = "missing submission" if name == "candidate" else "incomplete or missing SDK view"
            results[name] = dict(status="skipped", reason=reason, checked=0, total=total, compiled=0)
            continue
        symbol = "auto" if name in ("highc", "llvmc") else "f"
        results[name] = verifier.verify(elf, row["arch"], row["entry"], source, symbol, vectors, tools,
                                        compile_candidate=isolated if name == "candidate" else None,
                                        contract=contract, trap=name == "instrumented")
    keys = ("instance_id", "group_id", "split", "arch", "level", "duplicate_of")
    return {**{k: row[k] for k in keys}, "results": results, "body_alignment": alignment,
            "eligible": eligible(view, results, row["duplicate_of"]) if alignment == "match" else []}


def check(corpus, views, output, tools, *, jobs=1, candidates=None, image=None):
    fc.require(not output.exists(), f"output already exists: {output}")
    fc.require(not any(output.resolve().is_relative_to(root.resolve()) for root in (corpus, views)),
               "output must be outside both sealed input directories")
    fc.require(jobs > 0, "jobs must be positive")
    fc.require(bool(candidates) == bool(image), "supply --candidates and --compiler-image together")
    manifest = fc.verify_stage(corpus, "corpus")
    inputs_hash = fc.digest(corpus / "inputs/manifest.json")
    fc.require(inputs_hash == manifest["inputs_sha256"], "incorrect corpus inputs digest")
    rows = fc.read_rows(corpus / "instances.jsonl")
    population = {r["instance_id"]: r for r in rows}
    fc.require(rows and len(population) == len(rows), "empty or duplicate corpus population")
    observed = load_views(views, inputs_hash, population)
    instrument = any("contract" in r for r in rows)
    fc.require(not (candidates and instrument), "native integer corpus does not support isolated submissions")
    submitted, isolated = {}, None
    if candidates:
        submitted = indexed(fc.read_rows(candidates), population)
        fc.require(submitted, "empty candidate file")
        for entry in submitted.values():
            fc.require(set(entry) == {"instance_id", "expression"} and isinstance(entry["expression"], str),
                       "candidates require only instance_id and an unsigned expression")
        isolated = candidate.compiler(image)
    output.mkdir(parents=True)
    reports = []

    def run(row):
        key = row["instance_id"]
        return check_one(row, corpus, observed.get(key, {}), tools, isolated, submitted.get(key, {}),
                         instrument)

    # Write ordered receipts as work completes. No manifest until all checks finish.
    with ThreadPoolExecutor(max_workers=jobs) as pool, (output / "checks.jsonl").open("x", encoding="utf-8") as out:
        for report in pool.map(run, rows):
            out.write(json.dumps(report, sort_keys=True, separators=(",", ":")) + "\n")
            out.flush()
            reports.append(report)
    totals = summary(reports)
    for field in ("split", "arch", "level"):
        totals["by_" + field] = {key: summary([r for r in reports if r[field] == key])
                                 for key in sorted({r[field] for r in reports})}
    totals["published"] = {}
    # Static input/target pairs, not trainer messages. Never export held-out
    # test/regression answers or supply an SDK rendering as the reference.
    approved = output / "approved"
    approved.mkdir()
    for split in ("train", "valid"):
        for profile in PROFILES:
            pairs = []
            for r in reports:
                if r["split"] == split and profile in r["eligible"]:
                    key = r["instance_id"]
                    reference = fc.load(corpus / "truth" / (key + ".json"))["reference"]
                    contract = population[key].get("contract")
                    pairs.append({"instance_id": key, "abi": population[key]["abi"],
                                  "signature": integer.signature(contract) if contract else SIGNATURE,
                                  "input": observed[key][profile], "target": reference})
            fc.write_rows(approved / f"{split}-{profile}.jsonl", pairs)
            totals["published"][f"{split}-{profile}"] = len(pairs)
    fc.save(output / "summary.json", totals)
    fc.seal(output, "checks", corpus_sha256=fc.digest(corpus / "manifest.json"),
            views_sha256=fc.digest(views / "manifest.json"), tools=fc.tool_versions(tools),
            candidates_sha256=fc.digest(candidates) if candidates else None, compiler_image=image,
            checker={p.name: fc.digest(p) for p in (Path(__file__), Path(verifier.__file__),
                                                    Path(candidate.__file__), Path(integer.__file__),
                                                    verifier.MACHINE_PATH)})
    return totals


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--corpus", type=Path, required=True, help="trusted P0 corpus directory")
    parser.add_argument("--views", type=Path, required=True, help="trusted P1 SDK output")
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=1)
    parser.add_argument("--cc", default="clang")
    parser.add_argument("--ld", default="ld.lld")
    parser.add_argument("--candidates", type=Path, help="optional unsigned expression JSONL")
    parser.add_argument("--compiler-image", help="local, immutable Docker image ID for candidates only")
    args = parser.parse_args()
    totals = check(args.corpus, args.views, args.output_dir, fc.resolve_tools(cc=args.cc, ld=args.ld),
                   jobs=args.jobs, candidates=args.candidates, image=args.compiler_image)
    print(json.dumps(totals["routes"], sort_keys=True))
    passed = all(set(r["status"]) == {"match"} for r in totals["routes"].values())
    return 0 if passed and set(totals["body_alignment"]) == {"match"} else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, KeyError, TypeError, ValueError, subprocess.SubprocessError) as exc:
        sys.exit(f"check_function_corpus: {exc}")
