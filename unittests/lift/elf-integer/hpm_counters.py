#!/usr/bin/env python3
"""Execute original and rebuilt Zihpm ELF functions against QEMU virt hardware counters."""

import argparse
from pathlib import Path
import subprocess
import tempfile

from roundtrip import compile_elf, compiler_flags


COUNTERS = range(3, 32)
FORMS = {"csrrs": "zero", "csrrc": "zero", "csrrsi": "0", "csrrci": "0"}


def make_callees(profile):
    functions = []

    def function(name, body):
        functions.append(f".globl {name}\n.type {name},@function\n{name}:\n{body}\nret\n"
                         f".size {name},.-{name}\n")

    for index in COUNTERS:
        for form, operand in FORMS.items():
            function(f"read_{index}_{form}", f"{form} a0,hpmcounter{index},{operand}")
            if profile == "riscv32":
                function(f"high_{index}_{form}", f"{form} a0,hpmcounter{index}h,{operand}")
    if profile == "riscv32":
        function("wide_counter", "1: csrr a1,hpmcounter3h\ncsrr a0,hpmcounter3\n"
                 "csrr a2,hpmcounter3h\nbne a1,a2,1b")
    function("discard_counter", "csrr zero,hpmcounter3")
    return ".text\n" + "".join(functions)


def check_profile(args, work, profile, double_abi=False):
    bits = profile[-2:]
    isa = "ifd" if double_abi else "i"
    abi = ("ilp32" if bits == "32" else "lp64") + ("d" if double_abi else "")
    flags = [f"-march=rv{bits}{isa}_zicsr_zihpm", f"-mabi={abi}", "-mno-relax"]
    leaf, firmware, obj = work / "leaves.S", Path(__file__).with_name("hpm-firmware.S"), work / "firmware.o"
    leaf.write_text(make_callees(profile))
    (work / "hpm-indices.inc").write_text("#define HPM_INDICES " + ",".join(map(str, COUNTERS)) + "\n")
    (work / "string.h").write_text("#include <stddef.h>\nvoid *memcpy(void *, const void *, size_t);\n")
    subprocess.run([args.clang, *compiler_flags(profile), *flags, "-I", work, "-c", firmware, "-o", obj],
                   check=True)
    script = work / "virt.ld"
    script.write_text("ENTRY(_start) SECTIONS { . = 0x80000000; .text : { *(.text.boot) *(.text*) } "
                      ".rodata : { *(.rodata*) } .data : { *(.data*) } .bss : { *(.bss*) } }\n")

    def execute(source, route, optimization):
        binary = work / f"{profile}-{abi}-{route}{optimization}.elf"
        compile_flags = [*flags, f"-Wl,-T,{script}"]
        if source.suffix == ".c":
            compile_flags.append("-Werror=unused-value")
        compile_elf(args, work, profile, source, binary, "_start", optimization, [obj],
                    compile_flags)
        qemu = "qemu-system-" + profile
        subprocess.run([args.qemu_dir / qemu if args.qemu_dir else qemu,
                        "-machine", "virt", "-cpu", f"rv{bits},pmu-mask=0xfffffff8",
                        "-bios", "none", "-display", "none", "-monitor", "none", "-serial", "none",
                        "-kernel", binary], check=True, timeout=30)
        print(f"{profile} {abi} {route} {optimization} executed", flush=True)

    execute(leaf, "original", "-O2")
    original = work / "counters.elf"
    compile_elf(args, work, profile, leaf, original, "read_3_csrrs", extra_flags=flags)
    for route, command in (("highc", ["decompile"]), ("llvmc", ["decompile", "--llvm"]),
                           ("llvm", ["lift"])):
        output = work / ("counters.ll" if route == "llvm" else "counters.c")
        subprocess.run([args.neverd, *command, original, "-o", output], check=True)
        for optimization in ("-O0", "-O2"):
            execute(output, route, optimization)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("neverd", "clang", "ld"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--qemu-dir", type=Path, help="directory containing qemu-system-riscv32 and riscv64")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="neverd-zihpm-") as directory:
        for profile in ("riscv32", "riscv64"):
            for double_abi in (False, True):
                check_profile(args, Path(directory), profile, double_abi)


if __name__ == "__main__":
    main()
