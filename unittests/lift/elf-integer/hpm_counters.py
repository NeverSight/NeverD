#!/usr/bin/env python3
"""Execute original and rebuilt CSR accesses in QEMU system mode."""

import argparse
from pathlib import Path
import subprocess
import tempfile

from roundtrip import compile_elf, compiler_flags


COUNTERS = range(3, 32)
FORMS = {"csrrs": "zero", "csrrc": "zero", "csrrsi": "0", "csrrci": "0"}


MACHINE_CSRS = ("misa", "mvendorid", "marchid", "mimpid", "mhartid", "mconfigptr")


def function(name, body):
    return (f".globl {name}\n.type {name},@function\n{name}:\n{body}\nret\n"
            f".size {name},.-{name}\n")


def make_callees(profile):
    functions = []
    for index in COUNTERS:
        for form, operand in FORMS.items():
            functions.append(function(f"read_{index}_{form}", f"{form} a0,hpmcounter{index},{operand}"))
            if profile == "riscv32":
                functions.append(function(f"high_{index}_{form}", f"{form} a0,hpmcounter{index}h,{operand}"))
    if profile == "riscv32":
        functions.append(function("wide_counter", "1: csrr a1,hpmcounter3h\ncsrr a0,hpmcounter3\n"
                 "csrr a2,hpmcounter3h\nbne a1,a2,1b"))
    functions.append(function("discard_counter", "csrr zero,hpmcounter3"))
    return ".text\n" + "".join(functions)


def check_profile(args, work, profile, double_abi=False):
    (work / "hpm-indices.inc").write_text("#define HPM_INDICES " + ",".join(map(str, COUNTERS)) + "\n")
    run_firmware(args, work, profile, double_abi, make_callees(profile), "hpm-firmware.S",
                 "read_3_csrrs", "_zicsr_zihpm", ["-cpu", f"rv{profile[-2:]},pmu-mask=0xfffffff8"])


def check_machine_csrs(args, work, profile, double_abi=False):
    counters = ("mcycle", "minstret") + (("mcycleh", "minstreth") if profile == "riscv32" else ())
    csrs = MACHINE_CSRS + counters
    leaves = [function(f"read_{csr}_{form}", f"{form} a0,{csr},{src}")
              for csr in csrs for form, src in FORMS.items()]
    leaves.extend(function(f"discard_{csr}_{form}", f"{form} zero,{csr},{src}")
                  for csr in csrs for form, src in FORMS.items())
    forms = Path(__file__).with_name("machine-counter-writes.inc").read_text()
    leaves.append(forms + "\n" + "\n".join(f"counter_forms counter_leaf,{csr}" for csr in counters))
    (work / "machine-csrs.inc").write_text("#define MACHINE_CSRS " + ",".join(csrs) +
                                          "\n#define MACHINE_COUNTERS " + ",".join(counters) + "\n")
    bits = profile[-2:]
    architecture = "0x80001234" if bits == "32" else "0x8000000000001234"
    cpu = f"rv{bits},mvendorid=0x80000231,marchid={architecture},mimpid=0x5678"
    run_firmware(args, work, profile, double_abi, ".text\n" + "".join(leaves),
                 "machine-id-firmware.S", "read_mvendorid_csrrs", "_zicsr", ["-cpu", cpu, "-smp", "2"])


def check_misa_writes(args, work, profile, double_abi=False):
    forms = {"swap_reg": "csrrw a0,misa,a0", "write_reg": "csrw misa,a0",
             "set_reg": "csrrs a0,misa,a0", "clear_reg": "csrrc a0,misa,a0",
             "swap_imm": "csrrwi a0,misa,4", "write_imm": "csrwi misa,4",
             "set_imm": "csrrsi a0,misa,1", "clear_imm": "csrrci a0,misa,1",
             "dead_swap": "csrrw t0,misa,a0", "discard_set": "csrrs zero,misa,a0"}
    leaves = ".text\n.option norvc\n" + "".join(
        ".balign 4\n" + function(name, instruction) for name, instruction in forms.items())
    leaves += ".balign 4\n" + function("half_clear", ".2byte 0x0001\ncsrrc a0,misa,a0")
    leaves += ".balign 4\n" + function("sibling", "addi a0,a0,1")
    leaves += ".balign 4\n" + function("clear_difference", "csrrc a1,misa,a0\ncsrr a0,misa\nxor a0,a0,a1")
    run_firmware(args, work, profile, double_abi, leaves, "misa-write-firmware.S",
                 "swap_reg", "c_zicsr", [], spike=args.spike)


def run_firmware(args, work, profile, double_abi, leaves, harness, entry, extensions, cpu_options,
                 *, spike=None):
    bits = profile[-2:]
    isa = "ifd" if double_abi else "i"
    abi = ("ilp32" if bits == "32" else "lp64") + ("d" if double_abi else "")
    flags = [f"-march=rv{bits}{isa}{extensions}", f"-mabi={abi}", "-mno-relax"]
    leaf, firmware, obj = work / "leaves.S", Path(__file__).with_name(harness), work / "firmware.o"
    leaf.write_text(leaves)
    (work / "string.h").write_text("#include <stddef.h>\nvoid *memcpy(void *, const void *, size_t);\n")
    subprocess.run([args.clang, *compiler_flags(profile), *flags, *(["-DMISA_WRITABLE"] if spike else []), "-I", work, "-c", firmware, "-o", obj],
                   check=True)
    script = work / "virt.ld"
    script.write_text("ENTRY(_start) SECTIONS { . = 0x80000000; .text : { *(.text.boot) *(.text*) } "
                      ".rodata : { *(.rodata*) } .data : { *(.data*) } .bss : { *(.bss*) } }\n")

    def execute(source, route, optimization):
        binary = work / f"{profile}-{abi}-{route}{optimization}.elf"
        compile_flags = [*flags, f"-Wl,-T,{script}"]
        if harness == "misa-write-firmware.S" and route != "original" and optimization == "-O2":
            compile_flags += ["-mrelax", "-ffunction-sections"]
        if source.suffix == ".c":
            compile_flags.append("-Werror=unused-value")
        compile_elf(args, work, profile, source, binary, "_start", optimization, [obj],
                    compile_flags)
        if spike:
            subprocess.run([spike, f"--isa=RV{bits}IMAFDC", binary], check=True, timeout=30)
        else:
            qemu = "qemu-system-" + profile
            subprocess.run([args.qemu_dir / qemu if args.qemu_dir else qemu,
                            "-machine", "virt", *cpu_options,
                            "-bios", "none", "-display", "none", "-monitor", "none", "-serial", "none",
                            "-kernel", binary], check=True, timeout=30)
        print(f"{profile} {abi} {route} {optimization} executed", flush=True)

    execute(leaf, "original", "-O2")
    original = work / "counters.elf"
    compile_elf(args, work, profile, leaf, original, entry, extra_flags=flags)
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
    parser.add_argument("--spike", type=Path, help="run misa writes on a writable Spike hart")
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--misa-writes", action="store_true", help="exercise all misa update forms")
    selection.add_argument("--machine-csrs", "--machine-ids", action="store_true", help="exercise machine CSR reads and counter writes")
    args = parser.parse_args()
    if args.spike and not args.misa_writes:
        parser.error("--spike requires --misa-writes")
    check = check_misa_writes if args.misa_writes else check_machine_csrs if args.machine_csrs else check_profile
    with tempfile.TemporaryDirectory(prefix="neverd-zihpm-") as directory:
        for profile in ("riscv32", "riscv64"):
            for double_abi in (False, True):
                check(args, Path(directory), profile, double_abi)


if __name__ == "__main__":
    main()
