#!/usr/bin/env python3
"""Check a registered KUnit array generator or run an isolated test body.

Supply a catalogue from prepare_linux_modules.py with the matching kernel,
a test module and its providers. This checks a function in a stopped guest without
starting a KUnit runner or registering modules with the host.
"""
from __future__ import annotations

import argparse
import ctypes
import json
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "pluginsdk/python"))
from neverd_plugin import Execution, NeverDError, Session
from neverd_plugin.ffi import HostAPI


if __package__:
    from .linux_image import unique_object
    from .linux_kunit_case import prepare, prepare_resources, run_case
    from .linux_kunit_current import prepare_current
    from .linux_kunit_params import ABIS, catalogue, check, invoke, lookup, probe, select, stop_detail
else:
    from linux_image import unique_object
    from linux_kunit_case import prepare, prepare_resources, run_case
    from linux_kunit_current import prepare_current
    from linux_kunit_params import ABIS, catalogue, check, invoke, lookup, probe, select, stop_detail


def exercise(guest, arch, release):
    entry = lookup(guest, "example_gen_params")
    array = int(lookup(guest, "example_params_array"), 16)
    abi = ABIS[arch]
    count = 3 if release == "6.6" else 4
    previous = 0
    labels = []
    # In 6.18 the first argument is struct kunit *. Its params_array member
    # follows priv and parent. Guard the whole buffer around those four words.
    context = bytearray(1024)
    context[16:48] = b"\xa5" * 32
    for index in range(count + 1):
        desc = bytearray(b"\xa5" * 128)
        buffers = [desc, context] if release == "6.18" else [desc]
        previous, outputs = invoke(guest, abi, entry, previous, buffers)
        if index < count:
            check(previous == array + 4 * index, f"wrong pointer at index {index}")
            word = guest.command("read", address=hex(previous), size=4)
            value = int.from_bytes(bytes.fromhex(word["bytes_hex"]), "little")
            check(value == count - index - 1, f"wrong parameter at index {index}")
            label = f"example value {value}"
            desc[:len(label) + 1] = label.encode("ascii") + b"\0"
            labels.append(label)
        else:
            check(previous == 0, "parameter generator did not terminate")
        if release == "6.18" and index == 0:
            struct.pack_into("<4Q", context, 16, array, 0, count, 4)
        for output, expected in zip(outputs, buffers, strict=True):
            check(output == expected,
                  f"wrong output or guard bytes at index {index}")
    return {"entry": entry, "array": hex(array), "labels": labels, "calls": count + 1}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--library", required=True, type=Path, help="CPU-enabled libneverd")
    parser.add_argument("--modules", required=True, type=Path, help="prepared catalogue")
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--case", help="check only the array generator of this case")
    modes.add_argument("--run-case", help="run this test body with verified parameters, if any")
    parser.add_argument("--current-test", action="store_true",
                        help="with --run-case, bind the active context to current->kunit_test")
    parser.add_argument("--with-fixture", action="store_true",
                        help="with --run-case, invoke the registered per-test init and exit callbacks")
    parser.add_argument("--cleanup-resources", type=Path, metavar="HEAP.json",
                        help="with --run-case, verify and release guest heap resources via kunit.ko")
    parser.add_argument("--suite", help="select this suite if the case name repeats")
    parser.add_argument("--array", help="require this parameter array symbol")
    parser.add_argument("--max-params", type=int, help="limit for an array generator (default 256)")
    parser.add_argument("--arch", choices=("x86_64", "aarch64"))
    parser.add_argument("--release", choices=("6.6", "6.12", "6.18"),
                        help="KUnit example ABI and expected parameter set")
    parser.add_argument("--backend", default="unicorn", choices=("unicorn", "kvm", "hvf", "whp"))
    args = parser.parse_args(argv)
    if args.current_test and not args.run_case:
        parser.error("--current-test requires --run-case")
    if args.with_fixture and not args.run_case:
        parser.error("--with-fixture requires --run-case")
    if args.cleanup_resources and not args.run_case:
        parser.error("--cleanup-resources requires --run-case")
    name = args.case if args.case is not None else args.run_case
    if name is not None:
        if not name or args.arch or args.release:
            parser.error("--case and --run-case select the architecture and ABI from the module")
        if args.max_params is not None and args.max_params < 1:
            parser.error("--max-params must be positive")
    elif not args.arch or not args.release:
        parser.error("use --case, --run-case, or supply --arch and --release for the KUnit example")
    elif args.suite is not None or args.array is not None or args.max_params is not None:
        parser.error("--suite, --array and --max-params require --case or --run-case")
    try:
        host = HostAPI(ctypes.CDLL(str(args.library.resolve(strict=True))))
        modules = args.modules
        arch = args.arch
        resources = current_test = None
        if name:
            modules, module, kernel = catalogue(args.modules)
            with Session.open(host=host) as session:
                session.set_debug_info(enabled=False)
                session.load(module)
                if args.run_case:
                    body = prepare(session, kernel, args.suite, name, with_fixture=args.with_fixture)
                    arch = body.arch
                    if args.current_test:
                        current_test = prepare_current(session, kernel, body)
                    if args.cleanup_resources:
                        heap = json.loads(args.cleanup_resources.read_text(encoding="utf-8"),
                                          object_pairs_hook=unique_object)
                        check(isinstance(heap, dict) and isinstance(heap.get("linked_imports"), dict) and
                              "kunit" in heap["linked_imports"], "expected heap.linked_imports for kunit")
                        provider = next((m["image"] for m in modules["modules"] if m["id"] == "kunit"), None)
                        check(provider, "expected kunit.ko with catalogue ID kunit")
                        session.load(provider)
                        resources = prepare_resources(session, kernel, body)
                else:
                    selection = select(session, kernel, args.suite, name)
                    arch = selection[0]["arch"]

        environment = {
            "kind": "linux-kernel", "cpu": {"backend": args.backend},
            "module_id": "linux.target", "kernel_id": "linux.core", "resolve_dependencies": True,
        }
        if resources is not None:
            environment["heap"] = heap
        if arch == "aarch64":
            size = max(16384, (current_test.size + 4095) & ~4095) if current_test else 16384
            environment.update(current_task={"size": size}, shadow_call_stack=True)
        config = {"environment": environment, "run": {
            "pause_stages": ["loaded"], "limits": {"timeout_microseconds": 120000000},
        }}
        with Execution(config, modules=modules, host=host) as guest:
            loaded = guest.command("run")
            if loaded.get("stage") != "loaded":
                raise ValueError(stop_detail(loaded))
            if args.run_case:
                result = run_case(guest, body, array=args.array, limit=args.max_params,
                                  resources=resources, current_test=current_test)
            elif args.case:
                result = probe(guest, selection, array=args.array, limit=args.max_params or 256)
            else:
                result = exercise(guest, arch, args.release)
    except (OSError, NeverDError, KeyError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    print(json.dumps(result))
    if args.run_case and any(row["status"] == "KUNIT_FAILURE" for row in result["results"]):
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
