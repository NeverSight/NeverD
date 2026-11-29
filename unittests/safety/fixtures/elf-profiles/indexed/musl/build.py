"""Rebuild the n32 lookup ELFs with musl 1.2.5 and LLVM 22.1.6.

Supply the upstream source archive from https://musl.libc.org/releases/ .
COPYRIGHT contains its license and notices. The wrapper is NeverD test code.
"""

import argparse
import hashlib
from pathlib import Path
import subprocess
import tarfile
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("archive", type=Path)
parser.add_argument("--clang", default="clang")
parser.add_argument("--llvm-link", default="llvm-link")
parser.add_argument("--lld", default="ld.lld")
parser.add_argument("--verify", action="store_true",
                    help="check the same objects with qemu-mipsn32 and qemu-mipsn32el on PATH")
here = Path(__file__).resolve().parent
parser.add_argument("--output", type=Path, default=here.parents[1] / "binaries/indexed")
args = parser.parse_args()
digest = "a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4"
if hashlib.sha256(args.archive.read_bytes()).hexdigest() != digest:
    parser.error("expected the unmodified musl-1.2.5.tar.gz")
args.output.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    with tarfile.open(args.archive) as tar:
        tar.extractall(root, filter="data")
    musl = root / "musl-1.2.5"
    arch = musl / "arch/mipsn32"
    bits = root / "bits"
    bits.mkdir()
    (bits / "alltypes.h").write_bytes(subprocess.check_output(
        ["sed", "-f", musl / "tools/mkalltypes.sed", arch / "bits/alltypes.h.in",
         musl / "include/alltypes.h.in"]))
    include = ["-I" + str(p) for p in (root, arch, musl / "arch/generic",
                                        musl / "src/include", musl / "include")]
    for arch_name, target in (("mips-n32", "mips64"), ("mipsel-n32", "mips64el")):
        cc = [args.clang, "-target", target + "-unknown-linux-gnu", "-march=mips64r2",
              "-mabi=n32", "-mno-abicalls", "-fno-pic", "-O2", "-fno-builtin",
              "-ffreestanding", "-fno-stack-protector", "-Wno-shift-op-parentheses"]

        def module(source, name, *flags):
            out = root / (name + ".bc")
            subprocess.run([*cc, "-flto", "-fvisibility=hidden", "-nostdinc",
                            *include, *flags, "-c", source, "-o", out], check=True)
            return out

        copy = module(musl / "src/string/memcpy.c", "copy")
        move = module(musl / "src/string/memmove.c", "move")
        lookup = module(here / "musl_lookup.c", "lookup")
        variants = [
            ("lookup", copy, lookup, []),
            ("lookup-caller", copy, module(here / "controls.c", "caller", "-DCALLER_INITIALIZES"),
             ["-DCALLER_INITIALIZES"]),
            ("lookup-return-base", copy, module(here / "controls.c", "base", "-DRETURN_BASE"),
             ["-DRETURN_BASE"]),
            ("lookup-constant", module(here / "constant_writer.c", "constant"), lookup,
             ["-DCONSTANT_WRITER"]),
        ]
        if args.verify:
            subprocess.run([*cc, "-I" + str(arch), "-c", here / "start.S",
                            "-o", root / "start.o"], check=True)
        for case, implementation, wrapper, reference_flags in variants:
            # Select n32 at native code generation. Its triple alone also names n64.
            whole = root / "whole.bc"
            native = root / "whole.o"
            subprocess.run([args.llvm_link, implementation, move, wrapper, "-o", whole], check=True)
            subprocess.run([*cc, "-x", "ir", "-c", whole, "-o", native], check=True)
            subprocess.run([args.lld, "--gc-sections", "--build-id=none", "-e", "sample",
                            native, "-o", args.output / f"{arch_name}-{case}.elf"], check=True)
            if args.verify:
                subprocess.run([*cc, "-G0", *reference_flags, "-c", here / "reference.c",
                                "-o", root / "reference.o"], check=True)
                executable = root / "reference.elf"
                subprocess.run([args.lld, "--gc-sections", "--build-id=none", "-e", "_start",
                                root / "start.o", native, root / "reference.o", "-o", executable],
                               check=True)
                emulator = "qemu-mipsn32" if arch_name == "mips-n32" else "qemu-mipsn32el"
                subprocess.run([emulator, executable], check=True)
                print(f"{arch_name}-{case}: 2,048 reference cases passed")
