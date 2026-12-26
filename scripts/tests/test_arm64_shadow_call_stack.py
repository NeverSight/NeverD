#!/usr/bin/env python3
"""Check physical shadow-stack writeback and platform register live-ins in C."""

import argparse
from pathlib import Path
import re
import struct
import subprocess
import tempfile


RET = 0xD65F03C0
PUSH = 0xF800865E
POP = 0xF85F8E5E
SAVE_PLATFORM_REGISTER = (0xF9000012, 0xB9000012)  # str x18/w18, [x0]


def check(neverd, folder, base):
    image = folder / "code.bin"
    output = folder / "code.c"

    def decompile(words, route, platform="sysv"):
        image.write_bytes(struct.pack("<" + "I" * len(words), *words))
        result = subprocess.run(
            [neverd, "decompile", str(image), "--loader=binary", "--processor=aarch64",
             f"--platform={platform}", f"--load-base={base:#x}", f"--func={base:#x}",
             *route, "-o", str(output)],
            capture_output=True, text=True,
        )
        assert result.returncode == 0, (result.args, result.stdout, result.stderr)
        return output.read_text()

    for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
        # The child must see the advanced cursor. Returning must use the load
        # with writeback, even if C's compiler owns the final return sequence.
        body = decompile(
            (PUSH, 0x94000003, POP, RET, 0x52800220, RET), route
        )
        push = re.search(r"str %x?0, \[x18\], #8", body)
        pop = re.search(r"ldr %x?0, \[x18, #-8\]!", body)
        assert push and pop and push.start() < pop.start(), body
        assert re.search(rf"\bsub_{base + 16:X}\(", body[push.end():pop.start()], re.I), body
        assert "__builtin_trap()" not in body, body
        assert "return" in body[pop.end():], body

        for store in SAVE_PLATFORM_REGISTER:
            # The store makes each register view observable.
            assert "__builtin_trap()" in decompile((store, RET), route)
            for platform in ("windows", "darwin"):
                reserved = decompile((store, RET), route, platform=platform)
                assert "__builtin_trap()" not in reserved, reserved
                assert "__getReg(18)" in reserved or "mov %0, x18" in reserved, reserved


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        for base in (0x10000, 0x236400):
            check(args.neverd, Path(directory), base)


if __name__ == "__main__":
    main()
