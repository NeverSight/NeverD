#!/usr/bin/env python3
"""Explain coverage of one mapped arm64 Image without publishing a PAT."""

import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "signatures/scripts"))
from build_mapped_kernel import project, verify_matches
from build_vmlinux import collect_names, digest, load, load_check, reason, sha
from mapped_branches import branch_arguments, branch_counts, evidence_settings, linkage_counts
from mapped_references import check_reference_inputs, reference_inputs


def catalog_offsets(path, known):
    if path is None:
        return sorted(known)
    result = set()
    for number, line in enumerate(path.read_text().splitlines(), 1):
        if not re.fullmatch(r"(?:0x)?[0-9a-fA-F]+", line):
            raise ValueError(f"{path}:{number}: expected a hex file offset")
        address = int(line, 16)
        if address not in known or address in result:
            raise ValueError(f"{path}:{number}: unknown or repeated offset {line}")
        result.add(address)
    if not result:
        raise ValueError("empty catalog")
    return sorted(result)


def explain(image, sources, *, verify_branches=False, verify_callee_aliases=False,
            alternatives=None, references=None):
    """Observe donor evidence; only the real projector decides which sites survive."""
    offsets = defaultdict(list)
    for address, names in image.names.items():
        for name in names:
            offsets[name].append(address)
    eligibility = defaultdict(set)
    exact = defaultdict(lambda: defaultdict(set))

    def observe():
        for source in sources:
            for (index, start, size), names in source.functions.items():
                section = source.sections[index]
                blocked = reason(source, section.address + start, size)
                for name in names:
                    for address in offsets.get(name, ()):
                        eligibility[address].add(blocked)
                        if not blocked and image.data.startswith(section.data[start:start + size], address):
                            exact[address][size].add(name)
            yield source

    rows, sites = project(image, observe(), verify_branches=verify_branches,
                          verify_callee_aliases=verify_callee_aliases, alternatives=alternatives,
                          references=references)
    missing, bodies, common = {}, {}, {}
    starts = sorted(image.names)
    for address, end in zip(starts, starts[1:] + [len(image.data)]):
        if address in sites:
            continue
        rules = eligibility.get(address)
        sizes = exact.get(address)
        if not rules:
            missing[address] = "no_name"
        elif None not in rules:
            missing[address] = "ineligible:" + ",".join(sorted(rules))
        elif address % 4:
            missing[address] = "unaligned_entry"
        elif not sizes:
            missing[address] = "bytes_differ"
        elif len(sizes) != 1:
            missing[address] = "competing_lengths"
        else:
            size, names = next(iter(sizes.items()))
            if address + size > end:
                missing[address] = "interior_label"
                continue
            body = image.data[address:address + size]
            bodies[address] = body
            collect_names(common, body, names)

    # Project rejects a body at every copy, not just the offending site.
    for address, body in bodies.items():
        missing[address] = "unverified_copy" if common[body] else "disjoint_names"
    return rows, sites, missing


def audit(image, offsets, donors, neverd, catalog, *, verify_branches=False,
          verify_callee_aliases=False, alternatives=None, reference_map=None,
          export_versions=None, verify_cfi_markers=False):
    target = load_check(image, offsets)
    scope = catalog_offsets(catalog, target.names)
    identities = set()
    options = {"arm64_code": verify_branches}
    references, ref_settings = reference_inputs(target, reference_map, export_versions,
                                                verify_cfi_markers)
    if references is not None:
        options["arm64_objects"] = True

    def inputs():
        for path in donors:
            source = load("donor", path, None, **options)
            identity = source.metadata["vmlinux_sha256"]
            if identity in identities:
                raise ValueError(f"duplicate donor: {path}")
            identities.add(identity)
            yield source

    settings = evidence_settings(verify_callee_aliases, alternatives)
    rows, sites, missing = explain(target, inputs(), verify_branches=verify_branches,
                                   references=references, **settings)
    if not rows:
        raise ValueError("no corroborated patterns to replay")
    data = ("\n".join(rows) + "\n---\n").encode()
    with tempfile.TemporaryDirectory() as tmp:
        pat = Path(tmp) / f"kernel-{target.metadata['image_sha256']}.pat"
        pat.write_bytes(data)
        raw = subprocess.check_output([neverd, "sigs", image.resolve(), "--sig-file", pat, "--json"])
        seen = verify_matches(json.loads(raw), sites)
    if (digest(image) != target.metadata["image_sha256"] or
            digest(offsets) != target.metadata["map_sha256"]):
        raise ValueError("Image or map changed during audit")

    records = []
    for address in scope:
        if address in sites:
            status = "matched" if address in seen else "not_returned"
        else:
            status = missing[address]
        row = {"offset": hex(address), "names": sorted(target.names[address]),
               "status": status, "auto_name": seen.get(address, "")}
        if address in sites and "branch_proof" in sites[address]:
            proof = sites[address]["branch_proof"]
            row["branch_words"] = proof["changed_words"]
            if "references" in proof:
                row["reference_pairs"] = len(proof["references"])
                for key, field in (("export", "export_loads"), ("donor_marker", "marked_slots")):
                    count = sum(key in ref for ref in proof["references"])
                    if count:
                        row[field] = count
            if "alternatives" in proof:
                row["replacement_records"] = len(proof["alternatives"]["records"])
            groups = sum("callee_aliases" in e for e in proof["edges"])
            if groups:
                row["alias_edges"] = groups
        records.append(row)
    summary = {**target.metadata, "donors": sorted(identities), "pattern_sha256": sha(data),
               "catalog": len(scope), "counts": Counter(r["status"] for r in records),
               "automatic": sum(bool(r["auto_name"]) for r in records)}
    if verify_branches:
        summary["branch_check"] = branch_counts(sites, seen, scope)
        summary.update(settings)
    if references is not None:
        check_reference_inputs(reference_map, export_versions, ref_settings)
        summary.update(ref_settings)
        if export_versions is not None or verify_cfi_markers:
            summary["linkage_check"] = linkage_counts(sites, scope)
        summary["reference_check"] = branch_counts(sites, seen, scope, references=True)
    return records, summary


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("offsets", type=Path, help="complete text map in --check-map format")
    parser.add_argument("--catalog", type=Path,
                        help="one hex file offset per line; default: all map labels")
    parser.add_argument("--source", type=Path, action="append", required=True, metavar="VMLINUX")
    parser.add_argument("--run", type=Path, required=True, metavar="NEVERD")
    parser.add_argument("--output", type=Path, required=True, help="new private JSONL file")
    branch_arguments(parser)
    args = parser.parse_args()
    if args.output.exists():
        parser.error("output already exists")
    records, summary = audit(args.image, args.offsets, args.source, args.run, args.catalog,
                             verify_branches=args.verify_branches,
                             verify_callee_aliases=args.verify_callee_aliases,
                             alternatives=args.alternatives, reference_map=args.reference_map,
                             export_versions=args.export_versions,
                             verify_cfi_markers=args.verify_cfi_markers)
    with args.output.open("x", encoding="utf-8") as stream:
        for record in records:
            print(json.dumps(record), file=stream)
    print(json.dumps(summary, indent=2))
