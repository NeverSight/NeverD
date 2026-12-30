#!/usr/bin/env python3
"""Exercise the KUnit example parameter generator in a linked Android GKI guest.

Use prepare_linux_modules.py with the matching kernel, kunit-example-test.ko
and its kunit.ko provider. This checks a function in a stopped guest without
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
from neverd_plugin import Execution, NeverDError
from neverd_plugin.ffi import HostAPI


def check(condition, detail):
    if not condition:
        raise ValueError(detail)


def exercise(guest, arch, release):
    def lookup(name):
        result = guest.command("lookup", instance_id="linux.target", symbol=name)
        check(result["found"], f"missing {name} in kunit-example-test.ko")
        return result["address"]

    loaded = guest.command("run")
    check(loaded.get("stage") == "loaded", loaded)
    entry = lookup("example_gen_params")
    array = int(lookup("example_params_array"), 16)
    abi = {"x86_64": "sysv_amd64", "aarch64": "aapcs64"}[arch]
    count = 3 if release == "6.6" else 4
    previous = 0
    labels = []
    # In 6.18 the first argument is struct kunit *. Its params_array member
    # follows priv and parent. Guard the whole buffer around those four words.
    context = bytearray(1024)
    context[16:48] = b"\xa5" * 32
    for index in range(count + 1):
        desc = bytearray(b"\xa5" * 128)
        arguments = [{"value": hex(previous)}, {"buffer": 0}]
        buffers = [desc]
        if release == "6.18":
            arguments.insert(0, {"buffer": 1})
            buffers.append(context)
        invocation = {
            "abi": abi, "entry": entry, "arguments": arguments,
            "limits": {"instructions": 100000, "events": 10000,
                       "timeout_microseconds": 30000000},
            "buffers": [{"size": len(b), "input_hex": b.hex(), "capture": True}
                        for b in buffers],
        }
        guest.command("invoke", invocation=invocation)
        event = guest.command("run")
        check(event.get("reason") == "invocation_complete", event)
        call = event["invocation"]
        previous = int(call["value"], 16)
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
        for output, expected in zip(call["buffers"], buffers, strict=True):
            check(bytes.fromhex(output["bytes_hex"]) == expected,
                  f"wrong output or guard bytes at index {index}")
    return {"entry": entry, "array": hex(array), "labels": labels, "calls": count + 1}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--library", required=True, type=Path, help="CPU-enabled libneverd")
    parser.add_argument("--modules", required=True, type=Path, help="prepared catalogue")
    parser.add_argument("--arch", required=True, choices=("x86_64", "aarch64"))
    parser.add_argument("--release", required=True, choices=("6.6", "6.12", "6.18"),
                        help="KUnit example ABI and expected parameter set")
    parser.add_argument("--backend", default="unicorn", choices=("unicorn", "kvm", "hvf", "whp"))
    args = parser.parse_args()
    environment = {
        "kind": "linux-kernel", "cpu": {"backend": args.backend},
        "module_id": "linux.target", "kernel_id": "linux.core", "resolve_dependencies": True,
    }
    if args.arch == "aarch64":
        environment.update(current_task={"size": 16384}, shadow_call_stack=True)
    config = {"environment": environment, "run": {
        "pause_stages": ["loaded"], "limits": {"timeout_microseconds": 120000000},
    }}
    try:
        host = HostAPI(ctypes.CDLL(str(args.library.resolve(strict=True))))
        with Execution(config, modules=args.modules, host=host) as guest:
            result = exercise(guest, args.arch, args.release)
    except (OSError, NeverDError, KeyError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    print(json.dumps(result))
    return 0


if __name__ == "__main__":
    sys.exit(main())
