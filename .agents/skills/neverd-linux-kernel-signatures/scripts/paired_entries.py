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
from build_vmlinux import digest, load, reason, sha
from check_vmlinux_matches import score
from mapped_branches import branch_target
from neverd_plugin.ffi import HostAPI


def check_branches(sites, receipt, data, code):
    """Recompute all external B/BL edges, including unchanged displacements."""
    linked = {a: s for a, s in sites.items() if "branch_proof" in s}
    if len(linked) != receipt.get("branch_check", {"sites": 0})["sites"]:
        raise ValueError("inconsistent branch site count")
    if not linked:
        return

    entries = {(a, name) for (a, _), names in code.items() for name in names}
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
        if (not 0 < proof["changed_words"] <= len(expected) or
                [(e["offset"], int(e["image_offset"], 16)) for e in edges] != expected or
                any((dest, e["callee"]) not in entries for (_, dest), e in zip(expected, edges))):
            raise ValueError(f"unsupported external branch at {address:#x}")


def checked_sites(path, receipt, data, functions, *, code):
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
    check_branches(sites, receipt, data, code)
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


def audit(image, vmlinux, profile, sdk):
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

    # Keep sidecars out of both sessions. No save, symbol import or rename.
    with tempfile.TemporaryDirectory() as folder:
        copy, pat = Path(folder) / "Image", Path(folder) / name
        copy.write_bytes(data)
        pat.write_bytes(patterns)
        linked = "branch_check" in receipt
        target = load("target", vmlinux, copy, arm64_code=linked)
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
        sites = checked_sites(profile / "sites.jsonl", receipt, data, functions, code=code)
        api = HostAPI(ctypes.CDLL(str(sdk.resolve(strict=True))))
        original = replay(api, copy, pat, ())
        missing = sites.keys() - verify_matches(original, sites).keys()
        assisted = replay(api, copy, pat, sorted(missing)) if missing else original
        added = verify_replay(original, assisted, sites)

    symbols = subprocess.check_output(["llvm-nm", "--defined-only", "--no-sort", "-S",
                                       vmlinux.resolve()], text=True)
    stats = score(symbols.splitlines(), assisted, base, functions=functions)
    if stats["verified_addresses"] != len(sites) or stats["wrong_auto"]:
        raise ValueError(f"independent ELF verification failed: {stats}")
    if digest(vmlinux) != target.metadata["vmlinux_sha256"]:
        raise ValueError("target ELF changed during verification")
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
    args = parser.parse_args()
    print(json.dumps(audit(args.image, args.vmlinux, args.profile, args.sdk), indent=2))
