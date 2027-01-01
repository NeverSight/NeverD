#!/usr/bin/env python3
"""Write a Linux module catalogue for NeverD execution to standard output.

Select a primary file, a .ko basename inside --package, a modules.load request
or one driver using --modules-alias or --package-alias with --modalias
or --dtb and --node. Extra directories
and --provider-package images supply possible providers. The helper reads
module headers only for names reached through .modinfo.
The catalogue uses linux.target, optional linux.core and normalized provider IDs.
Use resolve_dependencies in the execution request to order and link them.
With --check-symbols, verify imports against --kernel and the selected
providers before publishing any catalogue or keeping staged files.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack
from functools import lru_cache
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import zlib

if __package__:
    from .linux_device_tree import add_overlay_arguments, selected_tree, tree_image_names
    from .linux_image import image_headers, kernel_exports, module_imports, module_records
    from .linux_image_zip import image_manifest, package_images, package_sources
    from .linux_initramfs import vendor_manifest
    from .linux_module_catalogue import MAX_INDEX, catalogue, select_driver, select_modalias
    from .linux_module_load import load_lists, load_target
    from .linux_module_package import MAX_PACKAGES, module_package, package_bootconfig
    from .linux_module_symbols import check_module_symbols
    from .linux_super import SuperImage
else:
    from linux_device_tree import add_overlay_arguments, selected_tree, tree_image_names
    from linux_image import image_headers, kernel_exports, module_imports, module_records
    from linux_image_zip import image_manifest, package_images, package_sources
    from linux_initramfs import vendor_manifest
    from linux_module_catalogue import MAX_INDEX, catalogue, select_driver, select_modalias
    from linux_module_load import load_lists, load_target
    from linux_module_package import MAX_PACKAGES, module_package, package_bootconfig
    from linux_module_symbols import check_module_symbols
    from linux_super import SuperImage


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", default="neverd", help="NeverD CLI path")
    link = parser.add_mutually_exclusive_group()
    link.add_argument("--kernel", type=Path, help="linked image or boot wrapper")
    link.add_argument("--kernel-image", help="stage this exact kernel .img from the ZIP or OTA payload")
    parser.add_argument("--image", action="append", default=[],
                        help="exact .img name in a ZIP or OTA payload, repeat for providers")
    parser.add_argument("--check-symbols", action="store_true",
                        help="require matching exports, requested CRCs and namespaces with the selected kernel")
    parser.add_argument("--module-dir", type=Path, action="append", default=[],
                        help="search this explicit directory recursively, repeatable")
    parser.add_argument("--package", type=Path,
                        help="local tar, tar.gz, raw or Android sparse ext4/EROFS, initramfs, "
                             "UKI, boot, init_boot, vendor_boot, single-device super, Android ZIP or OTA payload.bin")
    parser.add_argument("--provider-package", type=Path, action="append", default=[],
                        help="search lib/modules in another package for dependencies, "
                             "repeatable up to four packages total")
    listing = parser.add_mutually_exclusive_group()
    listing.add_argument("--list-images", action="store_true",
                         help="list exact .img names in an Android ZIP or OTA payload")
    listing.add_argument("--list-ramdisks", action="store_true",
                         help="show the vendor_boot table in --package and exit without staging")
    listing.add_argument("--list-partitions", action="store_true",
                         help="show the super partition table in --package and exit without staging")
    listing.add_argument("--list-bootconfig", action="store_true",
                         help="read stored Linux or Android bootconfig from --package without staging")
    listing.add_argument("--list-loads", action="store_true",
                         help="show modules.load requests in the primary package without staging")
    parser.add_argument("--load-list", help="exact modules.load path relative to --package-root")
    parser.add_argument("--load-index", type=int,
                        help="select a zero-based request from modules.load or --load-list")
    parser.add_argument("--partition", action="append", default=[],
                        help="exact super partition name, repeat for dependency partitions")
    parser.add_argument("--metadata-slot", type=int,
                        help="zero-based super metadata slot, default 0")
    parser.add_argument("--backup-metadata", action="store_true",
                        help="read the backup geometry and table of the selected super slot")
    parser.add_argument("--ramdisk-index", type=int, action="append",
                        help="zero-based vendor_boot v4 fragment index, repeat to share modules")
    parser.add_argument("--package-root", help="relative module tree inside the package "
                        "(default lib/modules, use unstripped for unstripped_modules.tar.gz)")
    parser.add_argument("--stage-dir", type=Path,
                        help="new directory for the selected package files")
    parser.add_argument("--timeout", type=int, default=240, help="seconds per tool invocation")
    parser.add_argument("--dtb", type=Path, help="select a driver for a device tree node")
    add_overlay_arguments(parser)
    parser.add_argument("--dtb-index", type=int, help="zero-based tree index")
    parser.add_argument("--node", help="absolute node path for --dtb")
    alias_args = parser.add_mutually_exclusive_group()
    alias_args.add_argument("--modules-alias", type=Path, help="matching local text modules.alias from depmod")
    alias_args.add_argument("--package-alias", nargs="?", default=argparse.SUPPRESS, metavar="PATH",
                            help="read the primary package's modules.alias, optionally by exact relative path")
    parser.add_argument("--modalias", help="select a driver by literal device alias")
    parser.add_argument("primary", nargs="?", type=Path, help="primary .ko, optionally compressed")
    args = parser.parse_args()
    packaged_alias = hasattr(args, "package_alias")
    if packaged_alias and not args.package:
        parser.error("--package-alias requires --package")
    has_alias = packaged_alias or args.modules_alias is not None
    by_load = args.list_loads or args.load_index is not None
    inspecting = args.list_ramdisks or args.list_partitions or args.list_bootconfig or args.list_images
    if args.dtb_image is not None and (args.dtb or not args.image or inspecting or by_load):
        parser.error("--dtb-image requires --image and driver selection without --dtb")
    if args.image and (not args.package or args.list_images):
        parser.error("--image requires --package without --list-images")
    if args.kernel_image is not None and (not args.image or inspecting or args.list_loads):
        parser.error("--kernel-image requires --image and a staged catalogue")
    if len(args.image) > 1 and (inspecting or args.list_loads):
        parser.error("list from a single --image")
    if len(args.image) > MAX_PACKAGES:
        parser.error(f"select at most {MAX_PACKAGES} package images")
    if args.load_list is not None and not by_load:
        parser.error("--load-list requires --list-loads or --load-index")
    if args.load_index is not None and (args.load_index < 0 or args.list_loads or inspecting):
        parser.error("use a nonnegative --load-index without a listing option")
    if args.check_symbols and not args.kernel and args.kernel_image is None:
        parser.error("--check-symbols requires --kernel or --kernel-image")
    if args.partition and (not args.package or args.ramdisk_index):
        parser.error("--partition requires --package without --ramdisk-index")
    if args.metadata_slot is not None or args.backup_metadata:
        if not (args.partition or args.list_partitions):
            parser.error("super metadata options require --partition or --list-partitions")
        if args.metadata_slot is not None and args.metadata_slot < 0:
            parser.error("--metadata-slot must be nonnegative")
    if inspecting:
        if not args.package or any((args.primary, args.stage_dir, args.package_root, args.kernel,
                                    args.module_dir, args.provider_package, args.ramdisk_index,
                                    args.dtb, args.dtb_index is not None, args.overlays, args.node, has_alias,
                                    args.modalias is not None, args.partition)):
            parser.error("list a --package without staging or module selection")
        try:
            if args.list_images:
                print(json.dumps(image_manifest(args.package), indent=2))
                return 0
            if not args.package.is_file():
                raise ValueError("expected a package file")
            with package_images(args.package, args.image) as (path, _, _), path.open("rb") as source:
                if args.list_partitions:
                    manifest = SuperImage(source, args.metadata_slot or 0, args.backup_metadata).manifest()
                elif args.list_bootconfig:
                    def uki_headers():
                        cli = shutil.which(args.neverd)
                        if not cli or args.timeout < 1:
                            raise ValueError("reading a UKI requires a CLI and a positive timeout")
                        return image_headers(cli, path, args.timeout)

                    manifest = package_bootconfig(source, uki_headers)
                else:
                    manifest = vendor_manifest(source)
                print(json.dumps(manifest, indent=2))
        except (OSError, ValueError, subprocess.TimeoutExpired) as error:
            print(error, file=sys.stderr)
            return 1
        return 0
    has_tree = args.dtb is not None or args.dtb_image is not None
    tree_selection = has_tree or args.dtb_index is not None or args.node is not None or bool(args.overlays)
    if by_load:
        if (not args.package or args.primary or tree_selection or has_alias or
                args.modalias is not None):
            parser.error("select a module load list in --package without other driver selection")
        if args.list_loads and (args.kernel or args.stage_dir or args.provider_package or
                                args.module_dir or len(args.partition) > 1):
            parser.error("list loads from a single source without staging, providers or kernel")
    elif args.primary is None:
        if args.modalias is not None and tree_selection:
            parser.error("--modalias cannot be combined with a device tree")
        if not has_alias or not (args.modalias or (has_tree and args.node)):
            parser.error("provide a primary .ko or an alias index with --modalias or a tree and --node")
        if not args.package and not args.module_dir:
            parser.error("select a driver from --module-dir or --package")
    elif tree_selection or has_alias or args.modalias is not None:
        parser.error("choose an explicit primary .ko or driver selection")
    cli = shutil.which(args.neverd)
    if (not cli and not args.list_loads) or args.timeout < 1:
        parser.error("provide an executable CLI and a positive timeout")
    packaged = bool(args.package or args.provider_package)
    if (packaged and not args.list_loads) != bool(args.stage_dir):
        parser.error("--stage-dir is required exactly when using a package")
    if args.package_root is not None and not args.package:
        parser.error("--package-root requires --package")
    if args.ramdisk_index and (not args.package or min(args.ramdisk_index) < 0):
        parser.error("--ramdisk-index requires --package and a nonnegative index")

    # The UKI may serve as both --package and --kernel, with the primary
    # module header read between the two requests.
    @lru_cache(maxsize=2)
    def headers(path):
        return image_headers(cli, path, args.timeout)

    def records(path):
        return module_records(cli, path, args.timeout)

    def verify(kernel, modules):
        counts = check_module_symbols(kernel_exports(cli, kernel, args.timeout), modules,
                                      lambda path: module_imports(cli, path, args.timeout), records)
        print(f"checked modules={len(modules)} symbols={counts['symbols']} "
              f"crcs={counts['versions']} namespaces={counts['namespaces']} "
              f"unresolved_weak={counts['weak']}", file=sys.stderr)

    try:
        with ExitStack() as stack:
            package = None
            kernel = args.kernel
            (path, providers, core), images = stack.enter_context(
                package_sources(args.package, args.image, args.kernel_image,
                                extra=tree_image_names(args)))
            if packaged:
                package = stack.enter_context(module_package(
                    path, args.package_root or "lib/modules", args.stage_dir, args.timeout,
                    args.ramdisk_index, headers if cli else None,
                    providers=[*providers, *args.provider_package], partitions=args.partition,
                    metadata_slot=args.metadata_slot, backup_metadata=args.backup_metadata))
            driver = None
            if has_alias:
                index = (package.alias_index(args.package_alias, MAX_INDEX) if packaged_alias
                         else args.modules_alias.open("rb"))
                with index as aliases:
                    if args.modalias:
                        driver = select_modalias(args.modalias, aliases)
                    else:
                        tree = selected_tree(args, files=images)
                        driver = select_driver(tree, args.node, aliases)
            if core is not None:
                kernel = package.stage_kernel(core)
            if args.list_loads:
                result = {"load_lists": load_lists(package, args.load_list)}
            else:
                primary = (load_target(package, args.load_list, args.load_index)
                           if args.load_index is not None else args.primary)
                result = catalogue(primary, kernel, args.module_dir, headers, package,
                                   driver=driver, records=records,
                                   verify=verify if args.check_symbols else None)
    except (OSError, EOFError, tarfile.TarError, zlib.error, ValueError, KeyError,
            subprocess.TimeoutExpired) as error:
        print(error, file=sys.stderr)
        return 1
    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
