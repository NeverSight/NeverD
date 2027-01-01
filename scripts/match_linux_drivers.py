#!/usr/bin/env python3
"""Find candidate Linux modules for explicit device aliases or device-tree nodes.

Use a modules.alias from the matching build, or query .modinfo in selected
files through NeverD. A match identifies a declared alias. It does not
enumerate a bus or establish load order or probe success.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys

if __package__:
    from .linux_device_tree import add_overlay_arguments, read_tree
    from .linux_image import module_records
    from .linux_module_catalogue import DriverAliases, device_bus, of_node
else:
    from linux_device_tree import add_overlay_arguments, read_tree
    from linux_image import module_records
    from linux_module_catalogue import DriverAliases, device_bus, of_node

MAX_NODES = 256


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dtb", nargs="?", type=Path, help="DTBs, Android DT table, boot v2 or vendor_boot")
    add_overlay_arguments(parser)
    parser.add_argument("--dtb-index", type=int)
    query = parser.add_mutually_exclusive_group(required=True)
    query.add_argument("--node", action="append", help="absolute device tree path, repeatable")
    query.add_argument("--modalias", action="append", help="literal device alias, repeatable")
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--modules-alias", type=Path, help="text modules.alias from depmod")
    source.add_argument("--module", type=Path, action="append", help="a .ko file, repeatable")
    parser.add_argument("--neverd", default="neverd", help="NeverD CLI for --module")
    parser.add_argument("--timeout", type=int, default=240, help="seconds per module")
    args = parser.parse_args()
    values = args.node or args.modalias
    if len(values) > MAX_NODES or len(set(values)) != len(values):
        parser.error(f"choose at most {MAX_NODES} distinct paths or aliases")
    if args.node and not args.dtb:
        parser.error("--node requires a device tree")
    if args.modalias and (args.dtb or args.dtb_index is not None or args.overlays):
        parser.error("--modalias cannot be combined with a device tree")
    try:
        if args.modalias:
            index = DriverAliases(device_bus(value) for value in args.modalias)
            rows = [{"modalias": value} for value in args.modalias]
        else:
            with args.dtb.open("rb") as stream:
                tree = read_tree(stream, args.dtb_index, overlays=args.overlays)
            rows = [of_node(tree, path) for path in args.node]
            index = DriverAliases()
        if args.modules_alias:
            with args.modules_alias.open("rb") as stream:
                index.load_index(stream)
        else:
            cli = shutil.which(args.neverd)
            if not cli or args.timeout < 1 or len(args.module) > 64:
                parser.error("provide an executable CLI, positive timeout and at most 64 modules")
            for path in args.module:
                path = path.resolve(strict=True)
                index.load_module(str(path), module_records(cli, path, args.timeout))
        for row in rows:
            row["candidates"] = index.match(row["modalias"])
        print(json.dumps({"aliases" if args.modalias else "nodes": rows}, indent=2))
    except (OSError, KeyError, ValueError, subprocess.TimeoutExpired) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
