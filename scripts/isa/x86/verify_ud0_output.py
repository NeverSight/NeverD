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
    "length_after_nop": "66 " * 13 + "0f ff",
    "length_after_16_nops": "66 " * 13 + "0f ff",
}
ENTRY_NOPS = {"length_after_nop": 1, "length_after_16_nops": 16}


def run(*args, **kwargs):
    return subprocess.run(args, check=True, text=True, **kwargs)


def check_unapplied_relocations(args, root):
    # A relocatable object can still contain the assembler's displacement
    # placeholder. Only the field that overlaps this UD0 affects the lift.
    for field in (4, 8):
        asm = root / f"relocation-{field}.s"
        obj = asm.with_suffix(".o")
        asm.write_text(f""".text
.globl sample
.type sample,@function
sample:
.byte 0x0f,0xff,0x84,0x25
.long 0
.size sample,.-sample
.long 0
.reloc sample+{field},R_X86_64_TLSGD,target
.section .tdata,"awT",@progbits
.globl target
.type target,@tls_object
target:
.long 1
.size target,.-target
""")
        run(args.clang, "-c", asm, "-o", obj)
        ir = asm.with_suffix(".ll")
        result = subprocess.run([args.neverd, "lift", obj, "-o", ir], text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if field == 4:
            if not result.returncode or "unsupported instruction" not in result.stdout:
                raise ValueError(f"{obj}: expected an unsupported unresolved UD0 tail\n{result.stdout}")
        elif result.returncode or "ud0" not in ir.read_text():
            raise ValueError(f"{obj}: relocation past UD0 prevented the lift\n{result.stdout}")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--neverd", required=True)
    p.add_argument("--llc", required=True)
    p.add_argument("--expect-llvm", choices=("native", "assembly"))
    p.add_argument("--clang", default="clang")
    p.add_argument("--neverc")
    p.add_argument("--objdump", default="objdump", help="GNU objdump for ELF symbols and sections")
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

        def sample_bytes(obj):
            # Noreturn functions can move to .text.unlikely. at O2. Locate the
            # function by its ELF symbol and keep its complete prologue.
            listing = run(args.objdump, "-h", "-t", obj, stdout=subprocess.PIPE).stdout
            rows = [line.split() for line in listing.splitlines()]
            symbol, = [r for r in rows if len(r) >= 6 and r[-4] == "F" and r[-1] == "sample"]
            section, = [r for r in rows if len(r) >= 7 and r[0].isdigit() and r[1] == symbol[-3]]
            relative = int(symbol[0], 16) - int(section[3], 16)
            size = int(symbol[-2], 16)
            if size <= 0 or relative < 0 or relative + size > int(section[2], 16):
                raise ValueError(f"{obj}: sample extends outside {symbol[-3]}")
            start = int(section[5], 16) + relative
            dest = obj.with_suffix(".bin")
            dest.write_bytes(obj.read_bytes()[start:start + size])
            return dest

        compilers = [("clang", args.clang)]
        if args.neverc:
            compilers.append(("neverc", args.neverc))
        capabilities = {}
        for label, compiler in compilers:
            features = run(compiler, "-E", "-P", "-x", "c", "-",
                           input="#if __has_builtin(__builtin_ia32_ud0)\nUD0\n#endif\n"
                                 "#ifdef __X86_NAKED_UD0__\nNAKED\n#endif\n",
                           stdout=subprocess.PIPE).stdout.split()
            capabilities[label] = {"builtin": "UD0" in features, "naked": "NAKED" in features}
        counts = Counter()
        ir_routes = set()
        check_unapplied_relocations(args, root)
        for name, hex_bytes in CASES.items():
            code = bytes.fromhex(hex_bytes)
            entry_bytes = bytes([0x90]) * ENTRY_NOPS.get(name, 0)
            case = root / name
            case.mkdir(exist_ok=True)
            asm = case / "source.s"
            asm.write_text(".text\n.globl sample\n.type sample,@function\nsample:\n.byte "
                           + ", ".join(map(str, entry_bytes + code)) + "\n.size sample, .-sample\n")
            original = case / "original.elf"
            run(args.clang, "-nostdlib", "-static", "-Wl,-e,sample", asm, "-o", original)
            reference = sample_bytes(original)
            if reference.read_bytes() != entry_bytes + code:
                raise ValueError(f"{name}: unexpected source function bytes")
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
                outputs.append(sample_bytes(obj))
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
                        flags = [compiler, "-std=gnu11", "-ffreestanding", *switches, f"-O{opt}"]
                        compiled_ir = obj.with_suffix(".ll")
                        run(*flags, "-S", "-emit-llvm", source, "-o", compiled_ir)
                        native = "@llvm.x86.ud0(" in compiled_ir.read_text()
                        required = capabilities[label]["naked" if len(code) == 15 else "builtin"]
                        if native != required:
                            raise ValueError(f"{compiled_ir}: expected native UD0 emission={required}")
                        run(*flags, "-c", source, "-o", obj)
                        outputs.append(sample_bytes(obj))
            for blob in outputs:
                raw = blob.read_bytes()
                if raw.count(code) != 1:
                    raise ValueError(f"{blob}: expected one {code.hex()}, got {raw.hex()}")
                if len(code) == 15 and raw[:raw.index(code)] != entry_bytes:
                    raise ValueError(f"{blob}: source entry-to-UD0 bytes changed")
            for cpu in cpus:
                for before in range(1, len(code) + 1):
                    for guard in (0, 1):
                        expected = observe(reference, len(entry_bytes), cpu, before, guard)
                        for blob in outputs:
                            offset = blob.read_bytes().index(code)
                            seen = observe(blob, offset, cpu, before, guard)
                            if seen != expected:
                                raise RuntimeError(f"{blob} cpu={cpu} before={before} "
                                                   f"guard={guard}: {seen} != {expected}")
                            counts[cpu, expected.split()[0]] += 1
        report = [{"cpu": cpu, "fault": fault, "comparisons": count}
                  for (cpu, fault), count in sorted(counts.items())]
        result = {"inputs": CASES, "entry_nops": ENTRY_NOPS, "llvm_emission": sorted(ir_routes), "compilers": capabilities,
                  "optimizations": ["O0", "O2"], "comparisons": report,
                  "unapplied_relocations": {"inside_displacement": "rejected", "past_ud0": "accepted"}}
        text = json.dumps(result, indent=2)
        if args.output_dir:
            (root / "report.json").write_text(text + "\n")
        print(text)


if __name__ == "__main__":
    main()
