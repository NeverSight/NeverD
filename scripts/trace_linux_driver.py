#!/usr/bin/env python3
"""Trace a Linux module's init_module and optional cleanup_module.

Use a linux-kernel execution JSON and explicit files for any providers.
A completed guest can return a negative init_status or retain active drivers.
Inspect the snapshots even when this command exits successfully.
"""
from __future__ import annotations

import argparse
import ctypes
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "pluginsdk/python"))
from neverd_plugin import Execution, NeverDError
from neverd_plugin.ffi import HostAPI

if __package__:
    from .linux_image import unique_object
    from .linux_module_providers import provider_paths
    from .prepare_linux_kernel import check_dependency_lifecycle, kernel_name
else:
    from linux_image import unique_object
    from linux_module_providers import provider_paths
    from prepare_linux_kernel import check_dependency_lifecycle, kernel_name


def driver_catalogue(env, module, kernel, providers):
    """Bind only explicitly supplied files, preserving the declared module order."""
    target = env["module_id"]
    paths = provider_paths(providers)
    kernel_id = env.get("kernel_id")
    if "kernel_id" in env and (not kernel_name(kernel_id, 128) or kernel_id == target):
        raise ValueError("kernel_id must be a distinct nonempty catalogue ID")
    if (kernel is not None) != ("kernel_id" in env):
        raise ValueError("supply --kernel and environment.kernel_id together")
    if target in paths or kernel_id in paths:
        raise ValueError("an import provider cannot reuse the primary module or kernel ID")
    auto = env.get("resolve_dependencies", False)
    if type(auto) is not bool or (auto and "dependency_ids" in env):
        raise ValueError("choose dependency_ids or resolve_dependencies")
    if auto:
        # The supervisor reads depends= and orders the selected providers.
        order = list(paths)
    else:
        order = env.get("dependency_ids", [])
        if (not isinstance(order, list) or not all(kernel_name(n, 128) for n in order) or
                len(set(order)) != len(order) or set(order) != set(paths)):
            raise ValueError("supply one --import-provider ID=MODULE per dependency_ids entry")
    if "dependency_lifecycle" in env:
        check_dependency_lifecycle(env, target)
        if not set(env["dependency_lifecycle"]).issubset(paths):
            raise ValueError("dependency_lifecycle needs an explicit file for each selected provider")

    def binding(name, file):
        path = file.resolve(strict=True)
        if not path.is_file():
            raise ValueError(f"expected a file for {name}")
        return {"id": name, "image": str(path)}

    modules = [binding(target, module)]
    if kernel is not None:
        modules.append(binding(kernel_id, kernel))
    modules.extend(binding(name, paths[name]) for name in order)
    return {"modules": modules}


def prepare(options, module, *, kernel=None, providers=()):
    if not isinstance(options, dict):
        raise ValueError("expected an execution configuration object")
    env = options.get("environment")
    if (not isinstance(env, dict) or env.get("kind") != "linux-kernel" or
            not kernel_name(env.get("module_id"), 128)):
        raise ValueError("expected a linux-kernel module with module_id")
    if env.get("symbol") != "init_module" or env.get("arguments"):
        raise ValueError("expected init_module without arguments")
    if "driver_registrations" in env:
        records = env["driver_registrations"]
        if not isinstance(records, list) or not records:
            raise ValueError("driver_registrations must be a nonempty list")
    stages = ["loaded"]
    managed = "dependency_lifecycle" in env
    if managed:
        stages.append("dependencies_ready")
    stages.append("returned")
    if env.get("cleanup"):
        stages.append("cleaned")
    if managed:
        stages.append("dependencies_cleaned")
    run = options.get("run", {})
    if not isinstance(run, dict) or run.get("pause_stages", stages) != stages:
        raise ValueError("omit run.pause_stages to let this script select the driver stages")
    config = {**options, "run": {**run, "pause_stages": stages}}
    return config, driver_catalogue(env, module, kernel, providers)


# Immutable image and ABI fields can be large. Store them once. Keep all
# other observations on the corresponding stop, including guest messages
# and fields added by newer supervisors.
LOAD_FIELDS = frozenset({
    "module_id", "image_sha256", "base", "size", "analysis_base", "relocatable",
    "relocations", "import_count", "symbol", "kernel_id", "kernel_sha256", "kernel_exports",
    "checked_versions", "bound_symbols", "dependency_source", "share_imports", "gki",
    "kernel_page_size", "entry", "cleanup_entry", "declared_imports", "device_tree",
    "spinlock_layout", "xarray_mark_shift", "mutex_owner", "per_cpu_base", "per_cpu_size",
    "per_cpu_source", "initial_per_cpu_offset", "current_task_base", "current_task_size",
    "shadow_stack_base", "shadow_stack_size", "invocation_shadow_stack_base",
    "bitmap_abi", "waitqueue_abi", "rwsem_layout", "rwlock_layout", "mutex_layout", "sk_buff_layout",
    "kstrtobool", "jiffies_address", "tick_hz",
})


def trace(guest):
    snapshots = []
    result = {"stages": snapshots}
    while True:
        event = guest.command("run")
        if event["state"] == "completed":
            break
        report = guest.command("inspect")["environment_report"]
        if not snapshots:
            result.update((key, value) for key, value in report.items()
                          if key in LOAD_FIELDS or key in ("driver_policy", "dmi"))
        snapshot = {key: value for key, value in report.items() if key not in LOAD_FIELDS}
        snapshot["stage"] = event["stage"]
        snapshots.append(snapshot)
        # Only step across the requested boundaries. A fault or exhausted
        # execution budget must remain visible with the last observed state.
        if event["state"] != "paused" or event["reason"] != "stage":
            break
        guest.command("resume")
    result["stop"] = event
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--library", type=Path, required=True, help="CPU-enabled libneverd")
    parser.add_argument("--options", type=Path, required=True, help="execution JSON")
    parser.add_argument("--kernel", type=Path, help="linked image named by environment.kernel_id")
    parser.add_argument("--import-provider", action="append", default=[], metavar="ID=MODULE",
                        help="bind a dependency by catalogue ID, repeat for each provider")
    parser.add_argument("module", type=Path, help="primary .ko, optionally compressed")
    args = parser.parse_args()
    try:
        options = json.loads(args.options.read_bytes(), object_pairs_hook=unique_object)
        config, modules = prepare(options, args.module, kernel=args.kernel, providers=args.import_provider)
        host = HostAPI(ctypes.CDLL(str(args.library.resolve(strict=True))))
        with Execution(config, modules=modules, host=host) as guest:
            result = trace(guest)
    except (OSError, NeverDError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    print(json.dumps(result, indent=2))
    return 0 if result["stop"]["state"] == "completed" else 1


if __name__ == "__main__":
    sys.exit(main())
