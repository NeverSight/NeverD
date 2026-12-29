#!/usr/bin/env python3
"""Require both native C routes to structure the same two-entry AArch64 loop."""

import argparse
from pathlib import Path
import re
import struct
import subprocess
import tempfile


def check(neverd, folder):
    image = folder / "loop.bin"
    # The first iteration can skip the prefix, but all retries start at it.
    # The prefix itself may skip the second store. Both paths use one latch.
    failures = []
    for entry in (0xB4000081, 0xB5000081):  # cbz / cbnz x1, second
        words = (
            0xD2800028,  # mov x8, #1
            0x92400803,  # and x3, x0, #7
            0xB4000143,  # cbz x3, done
            entry,
            0x91001508,  # prefix: add x8, x8, #5
            0xF9000048,  # str x8, [x2]
            0x37200068,  # tbnz w8, #4, latch
            0xCA010108,  # second: eor x8, x8, x1
            0xF9000448,  # str x8, [x2, #8]
            0x8B030108,  # latch: add x8, x8, x3
            0xD1000463,  # sub x3, x3, #1
            0xB5FFFF23,  # cbnz x3, prefix
            0xAA0803E0,  # done: mov x0, x8
            0xD65F03C0,  # ret
        )
        image.write_bytes(struct.pack(f"<{len(words)}I", *words))
        for route in ((), ("--llvm",), ("--llvm", "--llvm-opt=O0")):
            output = folder / "loop.c"
            output.unlink(missing_ok=True)
            subprocess.run(
                [neverd, "decompile", str(image), "--loader=binary",
                 "--processor=aarch64", "--load-base=0x401000",
                 "--func=0x401000", *route, "-o", str(output)],
                check=True,
            )
            code = output.read_text()
            jumps = re.findall(r"\bgoto\b|^\s*L_\w+:", code, re.MULTILINE)
            loops = re.findall(r"\b(?:while|for)\s*\(", code)
            stores = re.findall(r"^\s*\*.*? = ", code, re.MULTILINE)
            if (
                jumps or len(loops) != 1 or len(stores) != 2
                or "return " not in code or "__builtin_trap" in code
            ):
                failures.append(f"{entry:#x} {route or 'HighC'}:\n{code}")
    if failures:
        raise AssertionError("\n".join(failures))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        check(args.neverd, Path(directory))
