#!/usr/bin/env python3
"""Prepare private DWARF truth and a separately portable, anonymous SDK input tree."""
from __future__ import annotations

import argparse
from collections import Counter
import hashlib
from itertools import product
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

if __package__:
    from . import benchmark_binary_diff_corpus as dwarf, function_corpus as fc
    from .function_corpus_source import extract_definitions, integer
    from .function_corpus_verifier import validate_vectors
else:
    import benchmark_binary_diff_corpus as dwarf
    import function_corpus as fc
    from function_corpus_source import extract_definitions, integer
    from function_corpus_verifier import validate_vectors

TARGETS = ("x86_64", "aarch64")
LEVELS = ("O1", "Os")
SUPPORTED_LEVELS = ("O0", "O1", "O2", "Os")
DEBUG_ROOT = Path("/neverd-function-corpus")
FLAGS = ["-std=c11", "-ffreestanding", "-nostdinc", "-fno-builtin", "-fno-pic",
         "-fno-stack-protector", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
         "-fno-vectorize", "-fno-slp-vectorize", "-fno-jump-tables", "-fno-ident",
         "-Werror=date-time", "-g", "-gdwarf-4", "-fdebug-compilation-dir=" + str(DEBUG_ROOT)]


def validate_unit(unit):
    for field in ("id", "project", "family", "revision", "source_url", "license"):
        value = unit.get(field)
        fc.require(isinstance(value, str) and value.strip() and
                   value.strip().lower() not in ("unknown", "noassertion"), "missing " + field)
    fc.require(unit.get("split") in ("train", "valid", "test", "regression"), "invalid split")
    fc.require(unit.get("profile", "u64x3") in ("u64x3", integer.PROFILE), "unknown source profile")
    usage = unit.get("usage")
    fc.require(usage in ("training", "evaluation") and
               (unit["split"] != "train" or usage == "training"), "usage does not permit split")


def group_instances(rows):
    """Merge connected identities before accepting the caller's frozen partition."""
    owners, parents = {}, {}

    def find(key):
        while key != parents[key]:
            parents[key] = parents[parents[key]]
            key = parents[key]
        return key

    exact = {}
    for row in sorted(rows, key=lambda r: r["instance_id"]):
        key = row["instance_id"]
        fc.require(key not in parents, "duplicate instance")
        parents[key] = key
        for field in ("project", "family_id", "source_id", "normalized_sha256",
                      "shape_sha256", "binary_sha256", "body_sha256"):
            fingerprint = (field, row[field], row["arch"] if field == "body_sha256" else "")
            other = find(owners.setdefault(fingerprint, key))
            parent = find(key)
            parents[max(parent, other)] = min(parent, other)
        body = row["arch"], row["body_sha256"]
        row["duplicate_of"] = exact.get(body)
        exact.setdefault(body, key)
    splits = {}
    for row in rows:
        group = row["group_id"] = find(row["instance_id"])
        fc.require(splits.setdefault(group, row["split"]) == row["split"],
                   "cross-split project, source, normalized shape or executable duplicate: " + group)
    return splits


def _executable_text(stripped, names):
    from elftools.elf.elffile import ELFFile

    with stripped.open("rb") as stream:
        elf = ELFFile(stream)
        # Only the freestanding scalar profile. Don't redact runtime strings
        # or dynamic names after linking: that would invalidate the proof.
        for section in elf.iter_sections():
            fc.require(section.name in ("", ".text", ".shstrtab"),
                       "unexpected stripped section: " + section.name)
        text = elf.get_section_by_name(".text")
        fc.require(text is not None, "missing code")
        code = text.data()
        for name in ["program.c", str(DEBUG_ROOT), *names]:
            if len(name) >= 4:
                fc.require(name.encode() not in code, "source name retained in stripped code")
        return text["sh_addr"], code


def build_unit(unit, source, vectors, arch, level, tools, output, rejected, builds):
    flags = ["-target", arch + "-unknown-linux-gnu", "-" + level, *FLAGS]
    profile = unit.get("profile", "u64x3")
    if profile == integer.PROFILE:
        flags.extend(("-fwrapv", "-fsigned-char", "-Werror=uninitialized", "-Werror=unsequenced"))
    context = {"unit": unit["id"], "arch": arch, "level": level}

    def reject(name, reason):
        rejected.append({**context, "name": name, "reason": reason})

    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        shutil.copyfile(source, root / "program.c")
        definitions, unsupported = extract_definitions(tools["cc"], root, flags, profile=profile)
        for name, reason in unsupported.items():
            reject(name, reason)
        if not definitions:
            return []
        original, stripped = root / "original.elf", root / "input.elf"
        commands = [
            ("cc", *flags, "-c", "program.c", "-o", "program.o"),
            ("ld", "--threads=1", "-static", "--entry", next(iter(definitions)), "program.o", "-o", original.name),
            ("strip", "--strip-all", "--remove-section=.comment", "-o", stripped.name, original.name),
        ]
        for tool, *args in commands:
            run = subprocess.run([tools[tool], *args], cwd=root, capture_output=True, text=True, timeout=60)
            fc.require(run.returncode == 0, f"{tool} failed for {context}: {run.stderr}")
        bodies, inventory, layout = dwarf.inspect_elf(original, DEBUG_ROOT)
        dwarf.verify_stripped(layout, stripped)
        fc.require(not inventory["dynamic_symbol_count"], "dynamic symbols are not anonymous")
        start, code = _executable_text(stripped, definitions)
        reasons = {tuple(row["identity"]): row["reason"] for row in inventory["excluded"] if row["identity"]}
        binary = fc.digest(stripped)
        build_id = fc.identity(context, unit["source"]["sha256"], fc.digest(original))
        builds.append({**context, "build_id": build_id, "commands": commands,
                       "binary_sha256": binary, "excluded": inventory["excluded"]})
        shutil.copyfile(original, output / "truth" / (build_id + ".elf"))
        rows = []
        families = unit.get("families", {})
        fc.require(isinstance(families, dict) and all(isinstance(f, str) and f.strip()
                                                     for f in families.values()), "invalid families")
        if families:
            fc.require(set(families) == set(definitions) | set(unsupported),
                       "per-symbol families do not match the source definitions")
        for name, definition in definitions.items():
            identity = ("program.c", "program.c", name)
            if identity not in bodies:
                reject(name, reasons.get(identity, "no-unique-source-body"))
                continue
            if name not in vectors:
                reject(name, "no-independent-vectors")
                continue
            contract = definition.get("contract")
            validate_vectors(vectors[name], contract=contract)
            abi_fields = {"contract": contract} if contract else {}
            body = bodies[identity]
            pc, end = int(body["address"], 16), int(body["end"], 16)
            fc.require(start <= pc < end <= start + len(code), "function outside .text")
            normalized = definition["normalized"]
            shape = re.sub(r"\b[0-9]+[UL]*\b", "#", normalized)
            source_id = fc.identity(unit["project"], unit["revision"], unit["id"],
                                    unit["source"]["sha256"], identity)
            instance = fc.identity(build_id, pc)
            fc.save(output / "truth" / (instance + ".json"),
                    {**abi_fields, "name": name, "identity": identity, "definition": definition["definition"],
                     "reference": definition["reference"], "vectors": vectors[name]})
            rows.append({**context, **abi_fields, "project": unit["project"],
                         "family_id": families.get(name, unit["family"]),
                         "source_id": source_id, "instance_id": instance, "build_id": build_id,
                         "split": unit["split"], "entry": pc, "rva": pc - int(inventory["image_base"], 16),
                         "end": end, "binary_sha256": binary, "abi": "sysv" if arch == "x86_64" else "aapcs64",
                         "endian": "little", "normalized_sha256": fc.identity(normalized),
                         "shape_sha256": fc.identity(shape),
                         "body_sha256": hashlib.sha256(code[pc - start:end - start]).hexdigest()})
        destination = output / "inputs" / (binary + ".elf")
        if rows and not destination.exists():
            shutil.copyfile(stripped, destination)
        return rows


def prepare(spec_path, output, tools, targets=TARGETS, levels=LEVELS):
    for key, selected, choices in (("arch", targets, TARGETS), ("level", levels, SUPPORTED_LEVELS)):
        fc.require(selected and len(set(selected)) == len(selected) and set(selected) <= set(choices),
                   f"empty, repeated or unsupported {key}")
    spec = fc.load(spec_path)
    fc.require(spec["schema"] == "neverd.function.sources.v1" and
               isinstance(spec["units"], list) and spec["units"], "expected nonempty function source specification")
    fc.require(not output.exists(), f"output already exists: {output}")
    inputs = output / "inputs"
    inputs.mkdir(parents=True)
    truth = output / "truth"
    truth.mkdir()
    rows, rejects, builds, ids = [], [], [], set()
    for unit in spec["units"]:
        validate_unit(unit)
        fc.require(unit["id"] not in ids, "duplicate source unit id")
        ids.add(unit["id"])
        def retain(key, suffix):
            item = unit[key]
            path = dwarf.bench.checked_artifact(item, spec_path.parent)
            private = truth / (item["sha256"] + suffix)
            if not private.exists():
                shutil.copyfile(path, private)
                fc.require(fc.digest(private) == item["sha256"], "source changed while preparing corpus")
            return private

        source = retain("source", ".c")
        vectors = fc.load(retain("vectors", ".vectors.json"))
        fc.require(isinstance(vectors, dict), "expected a map of function vectors")
        for arch, level in product(targets, levels):
            rows.extend(build_unit(unit, source, vectors, arch, level, tools, output, rejects, builds))

    rows.sort(key=lambda row: row["instance_id"])
    groups = group_instances(rows)
    fc.save(output / "splits.json", groups)
    fc.write_rows(output / "instances.jsonl", rows)
    fc.write_rows(output / "rejects.jsonl", rejects)
    fc.write_rows(output / "builds.jsonl", builds)
    public = ("instance_id", "arch", "entry", "binary_sha256")
    fc.write_rows(inputs / "instances.jsonl", ({k: row[k] for k in public} for row in rows))
    fc.seal(inputs, "inputs")
    summary = {"units": len(ids), "builds": len(builds), "instances": len(rows), "groups": len(groups),
               "sources": len({r["source_id"] for r in rows}), "unique_bodies": sum(
                   r["duplicate_of"] is None for r in rows), "rejected": dict(Counter(r["reason"] for r in rejects))}
    producer = [Path(__file__), Path(fc.__file__), Path(dwarf.__file__),
                Path(__file__).with_name("function_corpus_source.py"), Path(integer.__file__),
                Path(__file__).with_name("function_corpus_verifier.py")]
    fc.seal(output, "corpus", sources=spec, summary=summary, tools=fc.tool_versions(tools),
            producer={p.name: fc.digest(p) for p in producer},
            inputs_sha256=fc.digest(inputs / "manifest.json"))
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--spec", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--cc", default="clang")
    parser.add_argument("--ld", default="ld.lld")
    parser.add_argument("--strip", default="llvm-strip")
    parser.add_argument("--arch", action="append", choices=TARGETS)
    parser.add_argument("--level", action="append", choices=SUPPORTED_LEVELS,
                        help="repeat to choose the matrix (default: O1, Os)")
    args = parser.parse_args()
    tools = fc.resolve_tools(cc=args.cc, ld=args.ld, strip=args.strip)
    summary = prepare(args.spec, args.output_dir, tools, args.arch or TARGETS, args.level or LEVELS)
    print(json.dumps(summary, sort_keys=True))
    return 0 if summary["instances"] else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, KeyError, TypeError, ValueError, subprocess.TimeoutExpired) as exc:
        sys.exit(f"prepare_function_corpus: {exc}")
