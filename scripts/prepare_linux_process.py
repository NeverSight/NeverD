#!/usr/bin/env python3
"""Prepare NeverD Linux ELF or Android native process options from a kernel.

The two inputs are read through the native loader. Output is one options
object for emulate. No workload runs and no host identity is consulted.
"""
from __future__ import annotations

import argparse
from copy import deepcopy
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys

if __package__:
    from .linux_cpu_topology import cpu_topology
    from .linux_device_tree import add_overlay_arguments, has_tree, kernel_inputs, property_files
    from .linux_image import image_headers, kernel_parameters, unique_object
else:
    from linux_cpu_topology import cpu_topology
    from linux_device_tree import add_overlay_arguments, has_tree, kernel_inputs, property_files
    from linux_image import image_headers, kernel_parameters, unique_object


def uts_entries(identity):
    """Five UTS strings shared by the supported kernels, as fixed file bytes."""
    uname = identity["uname"]
    entries = (("ostype", identity["sysname"]), ("osrelease", uname["release"]),
               ("version", uname["version"]), ("hostname", uname["nodename"]),
               ("domainname", uname["domainname"]))
    return {"/proc/sys/kernel/" + name: (value + "\n").encode() for name, value in entries}


def add_files(options, entries):
    files = options.setdefault("linux_files", {"files": []})
    if not isinstance(files, dict) or not isinstance(files.get("files"), list):
        raise ValueError("linux_files must contain a files array")
    known = set()
    for item in files["files"]:
        if not isinstance(item, dict) or not isinstance(item.get("path"), str):
            raise ValueError("each linux_files file needs a path")
        known.add(item["path"])
    for path, content in entries.items():
        if path in known:
            raise ValueError(f"file already declared at {path}")
        files["files"].append({"path": path, "bytes_hex": content.hex()})


def reconcile_rseq(kernel, features):
    """A disabled syscall is observable even without placement or TLS data."""
    built = features.get("CONFIG_RSEQ")
    if built not in (None, "y", "n"):
        raise ValueError("invalid CONFIG_RSEQ")
    absent = kernel.get("unavailable_syscalls", [])
    if not isinstance(absent, list):
        raise ValueError("linux_kernel.unavailable_syscalls must be an array")
    if built == "n":
        if "rseq" in kernel:
            raise ValueError("linux_kernel.rseq conflicts with CONFIG_RSEQ=n")
        if "rseq" not in absent:
            kernel["unavailable_syscalls"] = [*absent, "rseq"]
    elif built == "y" and "rseq" in absent:
        raise ValueError("unavailable_syscalls conflicts with CONFIG_RSEQ=y")
    if "rseq" not in kernel:
        return
    if ("rseq" in absent or features.get("CONFIG_DEBUG_RSEQ") == "y" or
            features.get("CONFIG_RSEQ_DEBUG_DEFAULT_ENABLE") == "y"):
        raise ValueError("linux_kernel.rseq conflicts with the missing or debug syscall")
    sample = kernel["rseq"]
    if not isinstance(sample, dict):
        raise ValueError("linux_kernel.rseq must be an object")
    if sample.get("abi") == "v2" and features.get("CONFIG_RSEQ_SLICE_EXTENSION") == "y":
        raise ValueError("v2 rseq requires CONFIG_RSEQ_SLICE_EXTENSION=n")
    if sample.get("abi") in ("extended", "v2") and features.get("CONFIG_SCHED_MM_CID") == "n":
        # include/linux/mm.h falls back to the CPU ID in this build.
        entries = sample.get("mm_cids")
        if not isinstance(entries, list) or any(
                not isinstance(row, dict) or row.get("cpu") != row.get("mm_cid")
                for row in entries):
            raise ValueError("mm_cids conflict with CONFIG_SCHED_MM_CID=n")


def process_options(kernel, guest, base, *, gki_from_image=False, uts_files=False,
                    proc_version=False, proc_config=None, tree=None, dt_properties=(),
                    topology=None):
    arch = kernel["arch"]
    identity = kernel.get("linux_identity")
    if (not identity or kernel["target_profile"]["domain"] != "kernel" or
            "linux_module" in kernel):
        raise ValueError("a linked Linux kernel with an unambiguous UTS identity is required")
    if (arch not in ("x86_64", "aarch64") or identity["machine"] != arch or
            guest["arch"] != arch or guest["format"] != "ELF" or
            guest["target_profile"]["domain"] == "kernel"):
        raise ValueError("expected a matching x86-64 or arm64 user ELF")
    features, page, hz = kernel_parameters(kernel)
    if not isinstance(base, dict):
        raise ValueError("process options must be an object")
    result = deepcopy(base)

    def declare(group, key, value):
        fields = result.setdefault(group, {})
        if not isinstance(fields, dict):
            raise ValueError(f"{group} must be an object")
        if key in fields and (type(fields[key]) is not type(value) or fields[key] != value):
            raise ValueError(f"kernel image conflicts with {group}.{key}")
        fields[key] = value

    declare("linux_kernel", "uname", dict(identity["uname"]))
    if page is not None:
        declare("linux_kernel", "page_size", page)
    if arch == "x86_64" and result["linux_kernel"].get("page_size", 4096) != 4096:
        raise ValueError("x86-64 requires 4 KiB pages")
    branch = identity.get("android_branch")
    if gki_from_image and not branch:
        raise ValueError("the kernel release has no Android branch label")
    if gki_from_image or (branch and "gki" in result["linux_kernel"]):
        # The native process parser owns the list of released GKI contracts.
        declare("linux_kernel", "gki", branch)
    reconcile_rseq(result["linux_kernel"], features)
    if hz is not None:
        declare("linux_time", "tick_hz", hz)
    entries = {}
    if topology is not None:
        granule = result["linux_kernel"].get("page_size", 4096)
        if type(granule) is not int or granule not in (4096, 16384, 65536):
            raise ValueError("invalid guest page size for CPU sysfs")
        placement, files = cpu_topology(topology, features, granule)
        declare("linux_kernel", "cpu", placement)
        entries.update(files)
    if uts_files:
        if any(features.get(k) == "n" for k in ("CONFIG_PROC_FS", "CONFIG_PROC_SYSCTL")):
            raise ValueError("kernel configuration disables proc sysctl files")
        entries.update(uts_entries(identity))
    if proc_version:
        version = identity.get("proc_version")
        if features.get("CONFIG_PROC_FS") == "n" or not version:
            raise ValueError("kernel image does not establish /proc/version")
        entries["/proc/version"] = version.encode()
    if proc_config is not None:
        if (features.get("CONFIG_IKCONFIG_PROC") != "y" or
                features.get("CONFIG_PROC_FS") == "n"):
            raise ValueError("/proc/config.gz requires CONFIG_IKCONFIG_PROC=y and procfs")
        # Use the original gzip member. A new compression can change the
        # timestamp, flags, length and the bytes a guest actually reads.
        config = kernel["linux_config"]
        packed = bytes.fromhex(proc_config["gzip_hex"])
        if (len(packed) != config["gzip_size"] or
                hashlib.sha256(packed).hexdigest() != config["gzip_sha256"]):
            raise ValueError("kernel configuration changed between header queries")
        entries["/proc/config.gz"] = packed
    if (tree is not None) != bool(dt_properties):
        raise ValueError("use --dtb or --dtb-image with at least one --dt-property")
    if tree is not None:
        entries.update(property_files(tree, dt_properties, features))
    if entries:
        add_files(result, entries)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", default="neverd", help="NeverD CLI path")
    parser.add_argument("--kernel", required=True, type=Path, help="linked image or boot wrapper or Android package")
    parser.add_argument("--kernel-image", metavar="NAME", help="exact kernel .img from the ZIP or full OTA")
    parser.add_argument("--options", type=Path, help="existing process options JSON file")
    parser.add_argument("--cpu-topology", type=Path,
                        help="JSON for task placement, optional allowed_cpus and five CPU sysfs files")
    parser.add_argument("--gki-from-image", action="store_true",
                        help="select the Android branch label in the UTS release")
    parser.add_argument("--uts-files", action="store_true",
                        help="add five initial /proc/sys/kernel strings to the closed file catalogue")
    parser.add_argument("--proc-version", action="store_true",
                        help="include the initial /proc/version line from the kernel image")
    parser.add_argument("--proc-config", action="store_true",
                        help="include the original /proc/config.gz for CONFIG_IKCONFIG_PROC=y")
    parser.add_argument("--dtb", type=Path, help="DTBs, Android DT table, boot v2 or vendor_boot v3/v4")
    add_overlay_arguments(parser)
    parser.add_argument("--dtb-index", type=int, help="zero-based tree index for --dtb")
    parser.add_argument("--dt-property", action="append", default=[],
                        help="exact /proc/device-tree/ or sysfs property path to expose, repeatable")
    parser.add_argument("--timeout", type=int, default=240, help="seconds per header query")
    parser.add_argument("guest", type=Path, help="user ELF executable or Android native library")
    args = parser.parse_args()
    cli = shutil.which(args.neverd)
    if not cli or args.timeout < 1:
        parser.error("provide an executable CLI and a positive timeout")
    selection = args.dtb_index is not None or args.dtb_image is not None or args.overlays
    if has_tree(args) != bool(args.dt_property) or (selection and not has_tree(args)):
        parser.error("use --dtb or --dtb-image with at least one --dt-property and optionally --dtb-index")
    try:
        return prepare(args, cli)
    except (OSError, KeyError, ValueError, subprocess.TimeoutExpired) as error:
        print(error, file=sys.stderr)
        return 1


def prepare(args, cli):
    with kernel_inputs(args) as (kernel_path, tree):
        base = (json.loads(args.options.read_text(encoding="utf-8"), object_pairs_hook=unique_object)
                if args.options else {})
        topology = None
        if args.cpu_topology:
            with args.cpu_topology.open("rb") as stream:
                raw = stream.read(1_048_577)
            if len(raw) > 1_048_576:
                raise ValueError("CPU topology exceeds 1 MiB")
            topology = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_object)
            if not isinstance(topology, dict):
                raise ValueError("CPU topology must be a JSON object")
        kernel = image_headers(cli, kernel_path, args.timeout)
        guest = image_headers(cli, args.guest, args.timeout)
        config = (image_headers(cli, kernel_path, args.timeout, kernel_config=True)
                  if args.proc_config else None)
        result = process_options(kernel, guest, base, gki_from_image=args.gki_from_image,
                                 uts_files=args.uts_files, proc_version=args.proc_version,
                                 proc_config=config, tree=tree, dt_properties=args.dt_property,
                                 topology=topology)
        print(json.dumps(result, separators=(",", ":"), allow_nan=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
