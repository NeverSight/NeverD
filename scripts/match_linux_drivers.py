#!/usr/bin/env python3
"""Find candidate Linux modules for explicit device-tree nodes, offline.

Use a modules.alias from the matching build, or query .modinfo in selected
files through NeverD. Results describe OF aliases, not bus enumeration,
module load order, probe success or permission to load a driver.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys

if __package__:
    from .linux_device_tree import read_tree
    from .linux_image import module_records
    from .linux_module_catalogue import DriverAliases, of_node
else:
    from linux_device_tree import read_tree
    from linux_image import module_records
    from linux_module_catalogue import DriverAliases, of_node

MAX_NODES = 256


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dtb", type=Path, help="DTBs, Android DT table, boot v2 or vendor_boot")
    parser.add_argument("--dtb-index", type=int)
    parser.add_argument("--node", action="append", required=True, help="absolute path, repeatable")
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--modules-alias", type=Path, help="text modules.alias from depmod")
    source.add_argument("--module", type=Path, action="append", help="a .ko file, repeatable")
    parser.add_argument("--neverd", default="neverd", help="NeverD CLI for --module")
    parser.add_argument("--timeout", type=int, default=240, help="seconds per module")
    args = parser.parse_args()
    if len(args.node) > MAX_NODES or len(set(args.node)) != len(args.node):
        parser.error(f"choose at most {MAX_NODES} distinct --node paths")
    try:
        with args.dtb.open("rb") as stream:
            tree = read_tree(stream, args.dtb_index)
        nodes = [of_node(tree, path) for path in args.node]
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
        for node in nodes:
            node["candidates"] = index.match(node["modalias"])
        print(json.dumps({"nodes": nodes}, indent=2))
    except (OSError, KeyError, ValueError, subprocess.TimeoutExpired) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
