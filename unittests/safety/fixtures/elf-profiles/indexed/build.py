#!/usr/bin/env python3
"""Build the native indexed-read controls with Clang and LLD."""

import argparse
from pathlib import Path
import subprocess
import tempfile


def main():
    source = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--clang", default="clang")
    parser.add_argument("--lld", default="ld.lld")
    parser.add_argument("--output", type=Path, default=source.parent / "binaries" / "indexed")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    n32 = ["-march=mips64r2", "-mabi=n32", "-mno-abicalls", "-fno-pic"]
    targets = {
        "mips-n32": ("mips64-unknown-linux-gnu", n32),
        "mipsel-n32": ("mips64el-unknown-linux-gnu", n32),
        "ppc32": ("powerpc-linux-gnu", ["-mcpu=powerpc"]),
        "riscv32-ilp32d": ("riscv32-linux-gnu", ["-march=rv32imafd", "-mabi=ilp32d"]),
        "riscv64-lp64d": ("riscv64-linux-gnu", ["-march=rv64imafd", "-mabi=lp64d"]),
    }
    with tempfile.TemporaryDirectory() as temporary:
        obj = Path(temporary) / "control.o"
        for profile, (target, flags) in targets.items():
            for case in ("append", "caller"):
                subprocess.run([args.clang, "-target", target, *flags, "-O2", "-ffreestanding",
                                "-fno-stack-protector", "-D" + case.upper(), "-c",
                                source / "controls.c", "-o", obj], check=True)
                subprocess.run([args.lld, "--build-id=none", "-e", "sample", obj, "-o",
                                args.output / f"{profile}-{case}.elf"], check=True)


if __name__ == "__main__":
    main()
