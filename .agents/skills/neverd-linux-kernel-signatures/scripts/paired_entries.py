#!/usr/bin/env python3
"""Recheck private arm64 PAT sites using the exact target ELF, not a near build."""

import argparse
import ctypes
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[4]
sys.path[:0] = [str(ROOT / "signatures/scripts"), str(ROOT / "pluginsdk/python")]
from build_mapped_kernel import verify_matches
from build_vmlinux import ImageCheck, digest, is_type_marker, load, reason, sha
from check_vmlinux_matches import score
from mapped_alternatives import AlternativeTable
from mapped_branches import branch_counts, branch_target, check_body, linkage_counts
from mapped_exports import read_versions
from mapped_references import ReferenceIndex
from neverd_plugin.ffi import HostAPI


def paired_table(receipt, data, section, base):
    if "alternatives" not in receipt:
        return None
    start, end = receipt["alternatives"]
    if not section or section[0] != base + start or section[1] != data[start:end]:
        raise ValueError("alternative table differs from the paired ELF")
    return AlternativeTable.from_image(data, (start, end))


def paired_versions(receipt, path):
    if ("export_versions_sha256" in receipt) != (path is not None):
        raise ValueError("supply --export-versions exactly when recorded in the profile")
    if path is not None:
        versions, fingerprint = read_versions(path)
        if fingerprint != receipt["export_versions_sha256"]:
            raise ValueError("export versions digest mismatch")
        return versions
    return None


def verify_export_sections(sections, data, base):
    for section in sections:
        if section.name not in ("__ksymtab", "__ksymtab_gpl", "__ksymtab_strings",
                                "__kcrctab", "__kcrctab_gpl"):
            continue
        pos = section.address - base
        if pos < 0 or not data.startswith(section.data, pos):
            raise ValueError("export table differs from the paired ELF")


def paired_references(proof, data, address, size, references):
    """Reconstruct both instruction streams. The paired ELF owns target data and slots."""
    if not references or not proof.get("references"):
        return False
    index, base = references
    donor = bytearray(data[address:address + size])
    for pos, word in proof.get("changes", []):
        if not (0 <= pos <= size - 4 and pos % 4 == 0 and 0 <= word < 1 << 32):
            return False
        struct.pack_into("<I", donor, pos, word)
    if sha(donor) != proof["donor_body_sha256"]:
        return False

    def paired_operand(src, dst, width):
        item = index.locate(base + dst, width)
        if not item:
            return None
        identity, raw = item
        if "export" in identity:
            if dst < 0 or not data.startswith(bytes(8), dst):
                return None
        elif (src, dst) in markers:
            # The paired ELF proves the slot and landing, not donor visibility.
            # Do not accept a marker as a target alias or a callee name.
            marker = markers[src, dst]
            if ("slot" not in identity or identity["slot"] != identity["callee"] + ".cfi_jt"
                    or not isinstance(marker, str) or not is_type_marker(marker)):
                return None
            identity = {**identity, "donor_marker": marker}
        elif "object" in identity:
            start = dst - identity["field"]
            if start < 0 or not data.startswith(raw, start):
                return None
            identity["sha256"] = sha(raw)
            if (src, dst) in linked:
                links = index.links(base + start, raw)
                if not links:
                    return None
                identity["links"] = links
        return identity

    markers = {(int(r["donor_va"], 16), int(r["image_offset"], 16)): r["donor_marker"]
               for r in proof["references"] if "donor_marker" in r}
    linked = {(int(r["donor_va"], 16), int(r["image_offset"], 16))
              for r in proof["references"] if "links" in r}
    entries = {}
    for edge in proof["edges"]:
        callee = {k: v for k, v in edge.items() if k.startswith("callee")}
        entries[int(edge["donor_va"], 16)] = int(edge["image_offset"], 16), callee
    rebuilt = check_body(donor, int(proof["donor_va"], 16), ImageCheck(data, {}, {}),
                         address, entries, paired_operand)
    return rebuilt == {k: v for k, v in proof.items() if k != "alternatives"}


def check_branches(sites, receipt, data, code, *, table=None, references=None):
    """Recompute all external B/BL edges, including unchanged displacements."""
    linked = {a: s for a, s in sites.items() if "branch_proof" in s}
    if len(linked) != receipt.get("branch_check", {"sites": 0})["sites"]:
        raise ValueError("inconsistent branch site count")
    count = sum("references" in s["branch_proof"] for s in linked.values())
    if (count != receipt.get("reference_check", {"sites": 0})["sites"] or
            ("reference_check" in receipt) != ("reference_map_sha256" in receipt)):
        raise ValueError("inconsistent reference site count")
    counts = linkage_counts(linked, linked)
    versions = "export_versions_sha256" in receipt
    markers = receipt.get("verify_cfi_markers") is True
    if (counts["marked_slots"] and not markers or counts["export_loads"] and not versions
            or ("verify_cfi_markers" in receipt) != markers
            or ("linkage_check" in receipt) != (versions or markers)
            or (versions or markers) and ("reference_check" not in receipt
                                         or counts != receipt["linkage_check"])):
        raise ValueError("inconsistent linkage evidence")
    if not linked:
        return

    entries = {}
    for (offset, length), names in code.items():
        entries.setdefault(offset, {})[length] = names
    for address, site in linked.items():
        size = site["donor_size"]
        if (address, size) not in code:
            raise ValueError(f"branch caller outside mapped code at {address:#x}")
        end = address + size
        expected = []
        for pc in range(address, end, 4):
            dest = branch_target(pc, struct.unpack_from("<I", data, pc)[0])
            if dest is not None and not address <= dest < end:
                expected.append((pc - address, dest))
        proof = site["branch_proof"]
        edges = proof["edges"]
        if "references" in proof or "changes" in proof:
            if not paired_references(proof, data, address, size, references):
                raise ValueError(f"unverified reference at {address:#x}")
        elif not 0 < proof["changed_words"] <= len(expected):
            raise ValueError(f"unsupported external branch at {address:#x}")
        if [(e["offset"], int(e["image_offset"], 16)) for e in edges] != expected:
            raise ValueError(f"unsupported external branch at {address:#x}")
        for (_, dest), edge in zip(expected, edges):
            extents = entries.get(dest, {})
            if not any(edge["callee"] in labels for labels in extents.values()):
                raise ValueError(f"unsupported external branch at {address:#x}")
            if "callee_aliases" in edge or (receipt.get("verify_callee_aliases") and
                                           any(len(labels) > 1 for labels in extents.values())):
                length = edge.get("callee_size")
                labels = [edge["callee"], *edge.get("callee_aliases", [])]
                if (receipt.get("verify_callee_aliases") is not True or len(labels) < 2 or
                        len(extents) != 1 or labels != sorted(extents.get(length, ())) or
                        sha(data[dest:dest + length]) != edge["callee_sha256"]):
                    raise ValueError(f"unverified branch aliases at {address:#x}")
        if "alternatives" in proof:
            tail = proof["alternatives"]
            limit = int(tail["end"], 16)
            if not table or table.witness(data, address, size, limit) != tail:
                raise ValueError(f"unverified alternative storage at {address:#x}")


def check_branch_ends(sites, symbols, base, image_size):
    """An omitted tail must not silently turn into an ordinary branch claim."""
    labels = set()
    for line in symbols:
        fields = line.split(maxsplit=3)
        if len(fields) == 4 and fields[2] in ("t", "T", "w", "W"):
            offset = int(fields[0], 16) - base
            if 0 <= offset < image_size:
                labels.add(offset)
    starts = sorted(labels)
    following = dict(zip(starts, starts[1:]))
    for address, site in sites.items():
        if "branch_proof" not in site:
            continue
        tail = site["branch_proof"].get("alternatives")
        end = int(tail["end"], 16) if tail else address + site["donor_size"]
        if following.get(address) != end:
            raise ValueError(f"unverified branch end at {address:#x}")


def checked_sites(path, receipt, data, functions, *, code, table=None, references=None):
    """An external text map alone cannot authorize a function entry or length."""
    sites, donors = {}, set(receipt["donors"])
    with path.open(encoding="utf-8") as lines:
        for line in lines:
            row = json.loads(line)
            address, size = int(row["offset"], 16), row["donor_size"]
            sources = row["sources"]
            if (address in sites or not isinstance(sources, dict) or not sources or
                    not sources.keys() <= functions.get((address, size), set()) or
                    not set(sources.values()) <= donors or
                    sha(data[address:address + size]) != row["body_sha256"]):
                raise ValueError(f"unsupported or repeated site at {address:#x}")
            sites[address] = row
    if not sites or len(sites) != receipt["corroborated_sites"]:
        raise ValueError("incomplete site list")
    check_branches(sites, receipt, data, code, table=table, references=references)
    return sites


def replay(api, image, pat, entries):
    session = api.call("neverd_session_create")
    if not session:
        raise RuntimeError("cannot create a NeverD session")
    try:
        if api.call("neverd_session_load", session, os.fsencode(image)) != 1:
            raise RuntimeError("cannot load the private Image copy")
        for address in entries:
            if api.call("neverd_func_create", session, address) != 0:
                raise RuntimeError(f"cannot supply entry {address:#x}")
        if api.call("neverd_apply_signature_file", session, os.fsencode(pat)) <= 0:
            raise RuntimeError("no matches for the private PAT")
        return json.loads(api.owned_string("neverd_sig_matches_json", session))
    finally:
        api.call("neverd_session_destroy", session)


def verify_replay(original, assisted, sites):
    before = verify_matches(original, sites)
    after = verify_matches(assisted, sites)
    if after.keys() != sites.keys():
        raise ValueError("paired replay did not recover every supported site")
    if any(name != before.get(address, "") for address, name in after.items()):
        raise ValueError("paired replay changed automatic naming")
    return sorted(after.keys() - before.keys())


def audit(image, vmlinux, profile, sdk, *, export_versions=None):
    receipt = json.loads((profile / "receipt.json").read_text())
    data = image.read_bytes()
    image_hash = sha(data)
    name = f"kernel-{image_hash}.pat"
    if (receipt["target_only"] is not True or name != receipt["file"] or
            image_hash != receipt["image_sha256"] or data[56:60] != b"ARM\x64"):
        raise ValueError("not the raw arm64 Image recorded in the private profile")
    patterns = (profile / name).read_bytes()
    if sha(patterns) != receipt["pattern_sha256"]:
        raise ValueError("PAT digest mismatch")

    versions = paired_versions(receipt, export_versions)

    # Keep sidecars out of both sessions. No save, symbol import or rename.
    with tempfile.TemporaryDirectory() as folder:
        copy, pat = Path(folder) / "Image", Path(folder) / name
        copy.write_bytes(data)
        pat.write_bytes(patterns)
        linked = "branch_check" in receipt
        has_refs = "reference_check" in receipt
        target = load("target", vmlinux, copy, arm64_code=linked, arm64_objects=has_refs)
        if not target.metadata["build_id"]:
            raise ValueError("paired replay requires a matching GNU build ID")
        base = next(s.address for s in target.sections.values() if s.name == ".head.text")
        functions, code = {}, {}
        for (i, offset, size), names in target.functions.items():
            section = target.sections[i]
            address = section.address + offset
            if reason(target, address, size):
                continue
            key = address - base, size
            functions[key] = names
            if linked and section.is_code(offset, size):
                code[key] = names
        table = paired_table(receipt, data, target.alternatives, base)
        references = None
        if has_refs:
            if versions is not None:
                verify_export_sections(target.objects[0].values(), data, base)
            references = ReferenceIndex.from_source(target, versions=versions), base
        sites = checked_sites(profile / "sites.jsonl", receipt, data, functions,
                              code=code, table=table, references=references)
        symbols = subprocess.check_output(["llvm-nm", "--defined-only", "--no-sort", "-S",
                                           vmlinux.resolve()], text=True).splitlines()
        if table is not None or has_refs:
            check_branch_ends(sites, symbols, base, len(data))
        api = HostAPI(ctypes.CDLL(str(sdk.resolve(strict=True))))
        original = replay(api, copy, pat, ())
        seen = verify_matches(original, sites)
        if has_refs and branch_counts(sites, seen, sites, references=True) != receipt["reference_check"]:
            raise ValueError("inconsistent reference replay")
        missing = sites.keys() - seen.keys()
        assisted = replay(api, copy, pat, sorted(missing)) if missing else original
        added = verify_replay(original, assisted, sites)

    stats = score(symbols, assisted, base, functions=functions)
    if stats["verified_addresses"] != len(sites) or stats["wrong_auto"]:
        raise ValueError(f"independent ELF verification failed: {stats}")
    if digest(vmlinux) != target.metadata["vmlinux_sha256"]:
        raise ValueError("target ELF changed during verification")
    if export_versions is not None and digest(export_versions) != receipt["export_versions_sha256"]:
        raise ValueError("export versions changed during verification")
    return {"image_sha256": image_hash, "pattern_sha256": receipt["pattern_sha256"],
            "vmlinux_sha256": target.metadata["vmlinux_sha256"],
            "build_id": target.metadata["build_id"], "sdk_sha256": digest(sdk),
            "default_addresses": len(sites) - len(added),
            "paired_only_offsets": [hex(a) for a in added], "verified": stats}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("vmlinux", type=Path)
    parser.add_argument("--profile", type=Path, required=True)
    parser.add_argument("--sdk", type=Path, required=True, help="trusted local libneverd shared library")
    parser.add_argument("--export-versions", type=Path, metavar="MODULE_SYMVERS",
                        help="the vmlinux version table bound to this profile, if any")
    args = parser.parse_args()
    print(json.dumps(audit(args.image, args.vmlinux, args.profile, args.sdk,
                           export_versions=args.export_versions), indent=2))
