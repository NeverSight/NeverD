"""Rebuild the indexed copy ELFs with musl 1.2.5 and LLVM 22.1.6.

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
                    help="check the same objects with the corresponding QEMU user emulators on PATH")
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
    n32 = ["-march=mips64r2", "-mabi=n32", "-mno-abicalls", "-fno-pic"]
    profiles = [
        ("mips-n32", "mips64-unknown-linux-gnu", n32, "mipsn32", "mipsn32"),
        ("mipsel-n32", "mips64el-unknown-linux-gnu", n32, "mipsn32", "mipsn32el"),
        ("ppc32", "powerpc-linux-gnu", ["-mcpu=powerpc"], "powerpc", "ppc"),
        ("riscv32-ilp32d", "riscv32-linux-gnu", ["-march=rv32imafd", "-mabi=ilp32d"], "riscv32", "riscv32"),
        ("riscv64-lp64d", "riscv64-linux-gnu", ["-march=rv64imafd", "-mabi=lp64d"], "riscv64", "riscv64"),
    ]
    for profile, target, flags, musl_arch, emulator in profiles:
        arch = musl / "arch" / musl_arch
        local = root / profile
        bits = local / "bits"
        bits.mkdir(parents=True)
        (bits / "alltypes.h").write_bytes(subprocess.check_output(
            ["sed", "-f", musl / "tools/mkalltypes.sed", arch / "bits/alltypes.h.in",
             musl / "include/alltypes.h.in"]))
        include = ["-I" + str(p) for p in (local, arch, musl / "arch/generic",
                                            musl / "src/include", musl / "include")]
        cc = [args.clang, "-target", target, *flags, "-O2", "-fno-builtin",
              "-ffreestanding", "-fno-stack-protector", "-Wno-shift-op-parentheses"]

        def module(source, name, *options):
            out = local / (name + ".bc")
            subprocess.run([*cc, "-flto", "-fvisibility=hidden", "-nostdinc",
                            *include, *options, "-c", source, "-o", out], check=True)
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
        is_n32 = musl_arch == "mipsn32"
        if is_n32:
            widths = {n: module(here / "musl_lookup.c", f"copy{n}", f"-DCOPY_WIDTH={n}")
                      for n in (1, 2)}
            variants.extend((f"copy{n}", copy, body, [f"-DCOPY_WIDTH={n}"])
                            for n, body in widths.items())
            partial = module(here / "controls.c", "partial", "-DCOPY_WIDTH=2", "-DPARTIAL_INIT")
            changed = module(here / "constant_writer.c", "changed", "-DKEEP_FIRST")
            variants.extend([
                ("copy2-partial", copy, partial, ["-DCOPY_WIDTH=2", "-DPARTIAL_INIT"]),
                ("copy2-changed", changed, widths[2], ["-DCOPY_WIDTH=2", "-DKEEP_FIRST"]),
            ])
        changed_move = None
        if target.startswith("riscv"):
            # Compile the callee separately so LTO cannot move its return adjustment
            # into the wrapper. The native wrapper must still end in a tail transfer.
            changed_move = local / "changed-move.o"
            subprocess.run([*cc, "-c", here / "changed_return.c", "-o", changed_move], check=True)
            variants.append(("lookup-callee-return", copy, lookup, ["-DRETURN_NEXT"]))
        if args.verify:
            subprocess.run([*cc, "-I" + str(arch), "-c", here / "start.S",
                            "-o", local / "start.o"], check=True)
        link = [args.lld, "--gc-sections", "--build-id=none"]
        for case, implementation, wrapper, reference_flags in variants:
            modules = [implementation, changed_move if case == "lookup-callee-return" else move, wrapper]
            if is_n32:
                # The triple also names n64. Select n32 again at native code generation.
                whole = local / "whole.bc"
                native = local / "whole.o"
                subprocess.run([args.llvm_link, *modules, "-o", whole], check=True)
                subprocess.run([*cc, "-x", "ir", "-c", whole, "-o", native], check=True)
            else:
                features = ["--mllvm=-mattr=+m,+a,+f,+d"] if target.startswith("riscv") else []
                subprocess.run([*link, *features, "--save-temps", "--lto-O2", "-e", "sample",
                                *modules, "-o", local / "lookup.elf"], check=True)
                native, = local.glob("lookup.elf*.lto.o")
            objects = [native, changed_move] if case == "lookup-callee-return" else [native]
            subprocess.run([*link, "-e", "sample", *objects, "-o",
                            args.output / f"{profile}-{case}.elf"], check=True)
            if args.verify:
                small_data = ["-G0"] if is_n32 else ["-msmall-data-limit=0"] if target.startswith("riscv") else []
                subprocess.run([*cc, *small_data, *reference_flags, "-c", here / "reference.c",
                                "-o", local / "reference.o"], check=True)
                executable = local / "reference.elf"
                subprocess.run([*link, "-e", "_start", local / "start.o", *objects,
                                local / "reference.o", "-o", executable], check=True)
                subprocess.run(["qemu-" + emulator, executable], check=True)
                print(f"{profile}-{case}: 2,048 reference cases passed", flush=True)
