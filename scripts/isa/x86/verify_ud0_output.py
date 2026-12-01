#!/usr/bin/env python3
"""Compare an ordinary Linux x64 ELF with its lifted and recompiled functions."""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
import subprocess
import tempfile


CASES = {
    "register": "0f ff c0",
    "locked": "f0 0f ff c0",
    "lock_repeat": "f2 f0 0f ff 40 00",
    "address_size": "67 0f ff 40 00",
    "sib_disp32": "67 48 0f ff 84 25 01 02 80 ff",
    "partial_disp32": "0f ff 84 25 44 33",
    "opcode_only": "0f ff",
    "length_limit": "66 " * 13 + "0f ff",
}


def run(*args, **kwargs):
    return subprocess.run(args, check=True, text=True, **kwargs)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--neverd", required=True)
    p.add_argument("--llc", required=True)
    p.add_argument("--expect-llvm", choices=("native", "assembly"))
    p.add_argument("--clang", default="clang")
    p.add_argument("--neverc")
    p.add_argument("--objcopy", default="objcopy")
    p.add_argument("--cpu", type=int, action="append")
    p.add_argument("--output-dir", type=Path)
    args = p.parse_args()
    cpus = args.cpu or [min(os.sched_getaffinity(0))]
    with tempfile.TemporaryDirectory() as tmp:
        root = args.output_dir or Path(tmp)
        root.mkdir(parents=True, exist_ok=True)
        probe = root / "probe"
        run(args.clang, "-std=c11", "-O2", "-Wall", "-Werror",
            Path(__file__).with_name("ud0_output_probe.c"), "-o", probe)

        def observe(blob, offset, cpu, before, guard):
            return run("taskset", "-c", str(cpu), probe, blob, str(offset),
                       str(before), str(guard), stdout=subprocess.PIPE).stdout.strip()

        def section(obj):
            dest = obj.with_suffix(".bin")
            run(args.objcopy, "-O", "binary", "-j", ".text", obj, dest)
            return dest

        compilers = [("clang", args.clang)]
        if args.neverc:
            compilers.append(("neverc", args.neverc))
        counts = Counter()
        ir_routes = set()
        for name, hex_bytes in CASES.items():
            code = bytes.fromhex(hex_bytes)
            case = root / name
            case.mkdir(exist_ok=True)
            asm = case / "source.s"
            asm.write_text(".text\n.globl sample\n.type sample,@function\nsample:\n.byte "
                           + ", ".join(map(str, code)) + "\n.size sample, .-sample\n")
            original = case / "original.elf"
            run(args.clang, "-nostdlib", "-static", "-Wl,-e,sample", asm, "-o", original)
            reference = section(original)
            if reference.read_bytes() != code:
                raise ValueError(f"{name}: original section contains bytes outside sample")
            ir = case / "lift.ll"
            run(args.neverd, "lift", original, "-o", ir)
            ir_text = ir.read_text()
            if "@llvm.x86.ud0(" in ir_text:
                ir_route = "native"
            elif "!neverd.x86.ud0" in ir_text:
                ir_route = "assembly"
            else:
                raise ValueError(f"{ir}: missing encoded UD0 call")
            if args.expect_llvm and ir_route != args.expect_llvm:
                raise ValueError(f"{ir}: expected {args.expect_llvm}, found {ir_route}")
            ir_routes.add(ir_route)
            outputs = []
            for opt in ("0", "2"):
                obj = case / f"llvm-O{opt}.o"
                run(args.llc, f"-O{opt}", "-filetype=obj", ir, "-o", obj)
                outputs.append(section(obj))
            for route, flags in (("highc", []), ("llvmc", ["--llvm"])):
                source = case / f"{route}.c"
                run(args.neverd, "decompile", *flags, "--func", "sample",
                    original, "-o", source)
                if "__builtin_ia32_ud0(" not in source.read_text():
                    raise ValueError(f"{source}: missing x64 UD0 builtin")
                for label, compiler in compilers:
                    for opt in ("0", "2"):
                        obj = case / f"{route}-{label}-O{opt}.o"
                        switches = ["-fno-builtin-mimalloc", "-fno-lto"] if label == "neverc" else []
                        run(compiler, "-std=gnu11", "-ffreestanding", *switches,
                            f"-O{opt}", "-c", source, "-o", obj)
                        outputs.append(section(obj))
            for blob in outputs:
                raw = blob.read_bytes()
                if raw.count(code) != 1:
                    raise ValueError(f"{blob}: expected one {code.hex()}, got {raw.hex()}")
            for cpu in cpus:
                for before in range(1, len(code) + 1):
                    for guard in (0, 1):
                        expected = observe(reference, 0, cpu, before, guard)
                        for blob in outputs:
                            offset = blob.read_bytes().index(code)
                            seen = observe(blob, offset, cpu, before, guard)
                            if seen != expected:
                                raise RuntimeError(f"{blob} cpu={cpu} before={before} "
                                                   f"guard={guard}: {seen} != {expected}")
                            counts[cpu, expected.split()[0]] += 1
        report = [{"cpu": cpu, "fault": fault, "comparisons": count}
                  for (cpu, fault), count in sorted(counts.items())]
        result = {"inputs": CASES, "llvm_emission": sorted(ir_routes), "compilers": [label for label, _ in compilers],
                  "optimizations": ["O0", "O2"], "comparisons": report}
        text = json.dumps(result, indent=2)
        if args.output_dir:
            (root / "report.json").write_text(text + "\n")
        print(text)


if __name__ == "__main__":
    main()
