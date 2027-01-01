#!/usr/bin/env python3
"""Find candidate Linux modules for a device, a tree node or a module request.

Read modules.alias or modules.builtin.modinfo directly or from a package. Alternatively,
query .modinfo in selected files through NeverD. A match identifies a
declared alias. It does not enumerate a bus or establish load order or
probe success.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import zlib

if __package__:
    from .linux_device_tree import add_overlay_arguments, selected_tree, tree_image_names
    from .linux_image import image_headers, module_records
    from .linux_image_zip import package_sources
    from .linux_module_catalogue import MAX_INDEX, DriverAliases, device_bus, index_providers, of_node
    from .linux_module_package import add_package_options, check_package_options, module_package
else:
    from linux_device_tree import add_overlay_arguments, selected_tree, tree_image_names
    from linux_image import image_headers, module_records
    from linux_image_zip import package_sources
    from linux_module_catalogue import MAX_INDEX, DriverAliases, device_bus, index_providers, of_node
    from linux_module_package import add_package_options, check_package_options, module_package

MAX_NODES = 256


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dtb", nargs="?", type=Path, help="DTBs, Android DT table, boot v2 or vendor_boot")
    add_overlay_arguments(parser)
    parser.add_argument("--dtb-index", type=int)
    query = parser.add_mutually_exclusive_group(required=True)
    query.add_argument("--node", action="append", help="absolute device tree path, repeatable")
    query.add_argument("--modalias", action="append", help="literal device alias, repeatable")
    query.add_argument("--request-name", action="append", help="literal module request without a bus prefix, repeatable")
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--modules-alias", type=Path, help="text modules.alias from depmod")
    source.add_argument("--builtin-modinfo", type=Path, help="modules.builtin.modinfo from the kernel build")
    source.add_argument("--module", type=Path, action="append", help="a .ko file, repeatable")
    add_package_options(parser, source)
    parser.add_argument("--module-dir", action="append", type=Path, default=[],
                        help="search these roots for direct names with --request-name and --modules-alias")
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--package-alias", metavar="PATH", help="exact modules.alias path under --package-root")
    selection.add_argument("--package-builtin", nargs="?", const=True, metavar="PATH",
                           help="read modules.builtin.modinfo under --package-root, optionally at this exact path")
    parser.add_argument("--neverd", default="neverd", help="NeverD CLI for --module or a UKI package")
    parser.add_argument("--timeout", type=int, default=240, help="seconds per module")
    args = parser.parse_args()
    values = args.node or args.modalias or args.request_name
    if len(values) > MAX_NODES or len(set(values)) != len(values):
        parser.error(f"choose at most {MAX_NODES} distinct paths or aliases")
    check_package_options(parser, args)
    if args.module_dir and not (args.request_name and args.modules_alias):
        parser.error("--module-dir requires --request-name and --modules-alias")
    if (args.image or args.package_alias is not None) and not args.package:
        parser.error("--image and --package-alias require --package")
    if args.package_builtin is not None and not args.package:
        parser.error("--package-builtin requires --package")
    if len(args.image) > 1 or len(args.partition) > 1:
        parser.error("select a single image and partition when matching drivers")
    if args.package and args.timeout < 1:
        parser.error("--package requires a positive timeout")
    shared = bool(args.package and args.dtb_image is not None and args.dtb in (None, args.package))
    if args.node and not (args.dtb or shared):
        parser.error("--node requires a device tree")
    if not args.node and (args.dtb or args.dtb_index is not None or args.dtb_image is not None or args.overlays):
        parser.error("only --node can be combined with a device tree")
    cli = shutil.which(args.neverd)
    if args.module and (not cli or args.timeout < 1 or len(args.module) > 64):
        parser.error("provide an executable CLI, positive timeout and at most 64 modules")
    try:
        result = match(args, cli, shared)
        print(json.dumps(result, indent=2))
    except (OSError, EOFError, KeyError, ValueError, tarfile.TarError, zlib.error,
            subprocess.TimeoutExpired) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


def match(args, cli, shared):
    with ExitStack() as stack:
        package = None
        images = None
        result = {}
        if args.package:
            (path, _, _), images = stack.enter_context(
                package_sources(args.package, args.image, extra=tree_image_names(args) if shared else ()))
            package = stack.enter_context(module_package(
                path, args.package_root or "lib/modules", None, args.timeout, args.ramdisk_index,
                (lambda p: image_headers(cli, p, args.timeout)) if cli else None, partitions=args.partition,
                metadata_slot=args.metadata_slot, backup_metadata=args.backup_metadata))
        if args.request_name:
            index = DriverAliases((), requests=True)
            rows = [{"name": value} for value in args.request_name]
            result["requests"] = rows
        elif args.modalias:
            index = DriverAliases(device_bus(value) for value in args.modalias)
            rows = [{"modalias": value} for value in args.modalias]
            result["aliases"] = rows
        else:
            tree = selected_tree(args, files=images if shared else None)
            rows = [of_node(tree, path) for path in args.node]
            index = DriverAliases()
            result["nodes"] = rows
        builtin = None
        if args.package_builtin is not None:
            path = None if args.package_builtin is True else args.package_builtin
            with package.alias_index(path, MAX_INDEX, builtin=True) as (relative, stream):
                result["package_builtin"] = relative
                builtin = index.load_builtin(stream)
        elif args.builtin_modinfo:
            with args.builtin_modinfo.open("rb") as stream:
                builtin = index.load_builtin(stream)
        elif package:
            with package.alias_index(args.package_alias, MAX_INDEX) as (relative, stream):
                result["package_alias"] = relative
                index.load_index(stream)
        elif args.modules_alias:
            with args.modules_alias.open("rb") as stream:
                index.load_index(stream)
        else:
            for path in args.module:
                path = path.resolve(strict=True)
                index.load_module(str(path), module_records(cli, path, args.timeout))
        if builtin is not None:
            files = builtin
        else:
            files = package.primary if package else index_providers(args.module_dir)
        for row in rows:
            if args.request_name:
                row["candidates"] = index.match_request(row["name"], files)
            else:
                row["candidates"] = index.match(row["modalias"])
            if builtin is not None:
                for candidate in row["candidates"]:
                    candidate.update(builtin[candidate["name"]])
            elif package or args.module_dir:
                count = "package_matches" if package else "directory_matches"
                for candidate in row["candidates"]:
                    candidate[count] = len(files.get(candidate["name"], ()))
        return result


if __name__ == "__main__":
    sys.exit(main())
