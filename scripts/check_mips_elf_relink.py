#!/usr/bin/env python3
"""Build and run freestanding MIPS programs through the public relink CLI."""

import argparse
from dataclasses import dataclass, replace
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import struct
import subprocess
import tempfile

from mips_relink_linkage import (FIXTURES, SET_THREAD_AREA, build_linkage_objects,
                                 inspect_linkage, linkage_startup, verify_linkage_objects)


ABIS = {
    "o32": ("mips", "gnu", 4001),
    "n32": ("mips64", "gnuabin32", 6058),
    "n64": ("mips64", "gnuabi64", 5058),
}
MODES = ("section", "inplace")
STATIC_PIE_LINK_FLAGS = ("-static", "-pie", "--no-dynamic-linker")
# The second replacement returns 2*x + 11 for each of the three startup calls.
SECOND_UPDATE_EXITS = {f"after-{first}-{mode}": 49 for first in MODES for mode in MODES}
SAVED_ASSEMBLY_FLAGS = ("-fintegrated-as", "-save-temps=obj")
C_CALL_UPGRADES = {"direct": "c-call-upgrade", "saved-replacement": "c-call-upgrade-saved",
                   "pic-saved-replacement": "c-call-upgrade-pic", "fp-compare": "o32-fp-compare-upgrade",
                   "fp-select": "fp-select-upgrade"}
PRODUCT_VERSION = 26
O32_FP_FLAGS = {"fpxx": ("-mfpxx",), "fp64": ("-mfp64", "-modd-spreg"),
                "fp64a": ("-mfp64", "-mno-odd-spreg")}
FP_INPUTS = ("caller.o", "start.o", "compare.o", "calc.o")
FP_UPGRADE_INPUTS = ("start.o", "caller.o", "calc.o")
STARTUP = """
    .set noreorder
    SET_NOAT
    .section .text.start,"ax",@progbits
    .globl _start
    .ent _start
_start:
    CALL_0
    SAVE_FIRST
    CALL_1
    SUM_FIRST_TWO
    CALL_7
    addu $4, $16, $2
    addiu $2, $zero, EXIT_NR
    syscall
    .end _start
"""
CALC = """
source_filename = "calc.c"
define i32 @calc(i32 %x) section ".text.calc" {
  %twice = shl i32 %x, 1
  %result = add i32 %twice, ADJUST
  ret i32 %result
}
@neighbor = constant i32 12345
"""
GROWING_CALC = """
source_filename = "calc.c"
define i32 @calc(i32 %x) nounwind section ".text.calc" {
  %a = xor i32 %x, 42
  %b = shl i32 %a, 2
  %c = add i32 %b, %x
  %d = lshr i32 %c, 3
  %e = xor i32 %c, %d
  %result = and i32 %e, 63
  ret i32 %result
}
@neighbor = constant i32 12345
"""
MIPS16_ENTRY = """
declare void @run_calls() noreturn
define void @_start() noreturn nounwind section ".text.start" align 4 {
  notail call void @run_calls()
  unreachable
}
"""
MIPS16_CALLER = """
declare i32 @calc(i32)
define i32 @invoke(i32 %x) nounwind section ".text.start" align 4 {
  %result = notail call i32 @calc(i32 %x)
  ret i32 %result
}
"""
LAYOUT = """
ENTRY(_start)
PROGRAM_HEADERS
SECTIONS {
  . = BASE_ADDRESS;
  .text : { *(.text.start) OLD_CALC *(.text) RESERVE } ENTRY_SEGMENT FILL
  NEW_CALC
  . = ALIGN(0x10000);
  .MIPS.abiflags : { *(.MIPS.abiflags) } DATA_SEGMENT
  .MIPS.options : { *(.MIPS.options) }
  .reginfo : { *(.reginfo) }
  .rodata : { *(.rodata*) }
  . = ALIGN(0x10000);
  .data : { *(.data*) }
  .got : { *(.got*) }
  .bss : { *(.bss*) }
}
"""


@dataclass(frozen=True)
class Profile:
    abi: str
    little: bool
    isa: str = "classic"
    release: int = 2
    shrinking: bool = False
    compressed_entry: bool = False
    historical_isa: int = 0
    linkage: str = ""
    gp64_o32: bool = False
    dwarf_version: int = 0
    entry_alias: bool = False
    c_call: bool = False
    saved_assembly: bool = False
    large_frame: bool = False
    optimization: str = "O2"
    c_pic: bool = False
    fp_select: bool = False
    o32_fp_abi: str = ""

    @property
    def high_address(self):
        return self.abi == "n64" and bool(self.shrinking or self.linkage or self.dwarf_version
                                          or self.entry_alias or self.c_call)

    @property
    def tls_model(self):
        return {"tls": "localexec", "tls-ie": "initialexec",
                "tls-bss": "localexec", "tls-bss-ie": "initialexec"}.get(self.linkage)

    @property
    def tls_blocks(self):
        return self.linkage in ("tls-bss", "tls-bss-ie")

    @property
    def soft_float(self):
        return self.linkage in ("pic-soft", "far-branches", "relocation-bounds", "branch-slots") or self.tls_blocks

    @property
    def name(self):
        suffix = f"{self.abi}-{'le' if self.little else 'be'}"
        if self.gp64_o32:
            suffix = "gp64-" + suffix
        if self.fp_select:
            if self.o32_fp_abi:
                suffix += f"-{self.o32_fp_abi}"
            return f"fp-select-{self.isa}-r{self.release}-{suffix}"
        if self.c_call:
            prefix = "c-call-large-frame" if self.large_frame else "c-call"
            if self.c_pic:
                prefix += f"-pic-r{self.release}"
            if self.optimization != "O2":
                prefix += "-" + self.optimization.lower()
            if self.saved_assembly:
                prefix += "-asm"
            return f"{prefix}-{self.isa}-{suffix}"
        if self.entry_alias:
            return f"entry-alias-{self.isa}-{suffix}"
        if self.dwarf_version:
            return f"dwarf{self.dwarf_version}-{suffix}"
        if self.linkage:
            return f"{self.linkage}-{self.isa}-r{self.release}-{suffix}"
        if self.historical_isa:
            return f"mips{self.historical_isa}-{suffix}"
        name = f"{self.isa}-r{self.release}-{suffix}" if self.shrinking else suffix
        return name + "-compressed-entry" if self.compressed_entry else name

    @property
    def triple(self):
        arch, env, _ = ABIS[self.abi]
        return f"{arch}{'el' if self.little else ''}-unknown-linux-{env}"

    @property
    def linux_sysroot(self):
        arch, env, _ = ABIS[self.abi]
        if self.release == 6:
            arch = f"mipsisa{self.release_isa_bits}r6"
        return f"{arch}{'el' if self.little else ''}-linux-{env}"

    @property
    def exit_nr(self):
        return ABIS[self.abi][2]

    @property
    def qemu(self):
        arch = {"o32": "mips", "n32": "mipsn32", "n64": "mips64"}[self.abi]
        return f"qemu-{arch}{'el' if self.little else ''}"

    @property
    def release_isa_bits(self):
        return 64 if self.gp64_o32 or self.abi != "o32" else 32

    @property
    def cpu(self):
        if self.historical_isa:
            return f"mips{self.historical_isa}"
        base = f"mips{self.release_isa_bits}"
        return base if self.release == 1 else f"{base}r{self.release}"


def profiles(version=PRODUCT_VERSION):
    for abi in ABIS:
        for little in (False, True):
            yield Profile(abi, little)
            if version >= 20:
                yield Profile(abi, little, linkage="entry-stack")
            if version >= 21:
                for isa in ("classic", "micromips"):
                    for release in (2, 6):
                        profile = Profile(abi, little, isa, release, c_call=True, fp_select=True)
                        yield profile
                        if version >= 22 and abi == "o32" and release == 2:
                            for fp_abi in O32_FP_FLAGS:
                                fp_profile = replace(profile, o32_fp_abi=fp_abi)
                                yield fp_profile
                                if version >= 23:
                                    yield replace(fp_profile, gp64_o32=True)
            if version == 1:
                continue
            if version >= 12:
                encodings = ("classic", "micromips", "mips16") if abi == "o32" else ("classic", "micromips")
                for isa in encodings:
                    yield Profile(abi, little, isa, compressed_entry=isa != "classic", entry_alias=True)
                    if version >= 13:
                        c_profile = Profile(abi, little, isa, compressed_entry=isa != "classic", c_call=True)
                        yield c_profile
                        if version >= 14:
                            yield replace(c_profile, saved_assembly=True)
                            if isa == "mips16":
                                yield replace(c_profile, large_frame=True)
                                yield replace(c_profile, large_frame=True, saved_assembly=True)
                        if version >= 15:
                            for level in ("O0", "Os", "O3"):
                                for saved in (False, True):
                                    yield replace(c_profile, optimization=level, saved_assembly=saved)
                        if version >= 17:
                            for release in ((2,) if isa == "mips16" else (2, 6)):
                                for saved in (False, True):
                                    yield replace(c_profile, c_pic=True, release=release,
                                                  compressed_entry=False, saved_assembly=saved)
            if version >= 11:
                for dwarf_version in (4, 5):
                    yield Profile(abi, little, dwarf_version=dwarf_version)
            if version >= 9:
                yield Profile(abi, little, linkage="callback-table")
            if version >= 8:
                yield Profile(abi, little, linkage="large-segments")
            if version >= 7:
                yield Profile(abi, little, linkage="init-arrays")
            if version >= 4:
                first_level = 1 if abi == "o32" else 3
                last_level = 3 if version == 4 and abi == "o32" else 5
                for level in range(first_level, last_level + 1):
                    yield Profile(abi, little, shrinking=True, historical_isa=level)
            for profile in scalar_release_profiles(abi, little, version):
                yield profile
                if version >= 5 and abi == "o32":
                    yield replace(profile, gp64_o32=True)

            if version >= 26 and abi == "o32":
                r1 = Profile(abi, little, "mips16", release=1, shrinking=True)
                yield r1
                yield replace(r1, compressed_entry=True)

            if version >= 4:
                workloads = ("pic-hard", "pic-soft", "small-data", "tls", "tls-ie")
                if version >= 6:
                    workloads += ("tls-bss", "tls-bss-ie")
                if version >= 18:
                    workloads += ("relocation-bounds",)
                for release in (2, 6):
                    for isa in ("classic", "micromips"):
                        for linkage in workloads:
                            yield Profile(abi, little, isa, release, linkage=linkage)
                        if version >= 19:
                            yield Profile(abi, little, isa, release, linkage="branch-slots")
                if abi == "o32":
                    for linkage in workloads:
                        yield Profile(abi, little, "mips16", linkage=linkage)
                    if version >= 6:
                        yield Profile(abi, little, "mips16", linkage="far-branches")
                yield Profile(abi, little, linkage="dsp")
                yield Profile(abi, little, release=5, linkage="msa")


def scalar_release_profiles(abi, little, version):
    for isa in ("classic", "micromips"):
        releases = (2, 6)
        if version >= 4:
            releases = (1, 2, 3, 5, 6) if isa == "classic" else (2, 3, 5, 6)
        for release in releases:
            profile = Profile(abi, little, isa, release, shrinking=True)
            yield profile
            if isa == "micromips" and version >= 3:
                yield replace(profile, compressed_entry=True)
    if abi == "o32":
        profile = Profile(abi, little, "mips16", shrinking=True)
        yield profile
        if version >= 3:
            yield replace(profile, compressed_entry=True)


def startup(profile):
    if profile.entry_alias or profile.c_call:
        finish = ((FIXTURES / "entry_exit.s").read_text()
                  .replace("EXIT_ISA", ".set micromips" if profile.isa == "micromips" else "")
                  .replace("EXIT_NR", str(profile.exit_nr)))
        return linkage_startup(profile, "run_calls") + "\n" + finish if profile.c_pic else finish
    source = STARTUP
    callee = "invoke" if profile.isa == "mips16" else "calc"
    for value in (0, 1, 7):
        arg = f"addiu $4, $zero, {value}"
        call = f"{arg}\n    balc {callee}" if profile.release == 6 else f"jal {callee}\n    {arg}"
        source = source.replace(f"CALL_{value}", call)
    # Cover the scratch registers used by the larger body in both versions.
    save = "move $1, $2\n    move $16, $1" if profile.shrinking else "move $16, $2"
    add = "addu $3, $16, $2\n    move $16, $3" if profile.shrinking else "addu $16, $16, $2"
    if profile.compressed_entry:
        if profile.isa == "mips16":
            source = source.replace("_start", "run_calls")
        else:
            source = ".set micromips\n" + source
            save = "addu $1, $2, $zero\n    addu $16, $1, $zero"
            add = "addu $3, $16, $2\n    addu $16, $3, $zero"
    return (source.replace("SAVE_FIRST", save).replace("SUM_FIRST_TWO", add)
            .replace("SET_NOAT", ".set noat" if profile.shrinking else "")
            .replace("EXIT_NR", str(profile.exit_nr)))


def calculator(profile, updated):
    if profile.entry_alias:
        return (FIXTURES / "entry_alias.ll").read_text().replace("STATUS", "37" if updated else "25")
    if profile.dwarf_version:
        return ((FIXTURES / "debug_calc.ll").read_text()
                .replace("DWARF_VERSION", str(profile.dwarf_version))
                .replace("SOURCE_LINE", "29" if updated else "14")
                .replace("ADJUST", "7" if updated else "3"))
    if not profile.shrinking:
        return CALC.replace("ADJUST", "7" if updated else "3")
    # A changing FDE size would legitimately change loaded bytes outside calc.
    ir = CALC.replace('section ".text.calc"', 'nounwind section ".text.calc"')
    if updated:
        return ir.replace("  %twice = shl i32 %x, 1\n", "").replace("%twice, ADJUST", "%x, 7")
    return ir.replace("shl i32 %x, 1", "mul i32 %x, 9").replace("ADJUST", "3")


def layout(profile, section, *, split_entry=False, fp_upgrade=False, version=PRODUCT_VERSION):
    base = 0x120000000 if profile.high_address else 0x400000
    map_headers = profile.linkage == "entry-stack" or profile.fp_select
    headers = ""
    if split_entry or map_headers:
        file_headers = " FILEHDR PHDRS" if map_headers else ""
        separate_code = " code PT_LOAD FLAGS(5);" if split_entry else ""
        headers = f"PHDRS {{ startup PT_LOAD{file_headers} FLAGS(5);{separate_code} data PT_LOAD FLAGS(6); }}"
    calc = (".calc.update ALIGN(0x10000) : { *(.text.calc) } :code" if split_entry else
            ".calc.update ALIGN(0x1000) : { *(.text.calc) }")
    script = LAYOUT
    if map_headers:
        script = script.replace("BASE_ADDRESS;", "BASE_ADDRESS + SIZEOF_HEADERS;")
    elif profile.linkage == "relocation-bounds":
        anchor = "0x12347fff7fff8000" if profile.abi == "n64" else "0x12348000"
        script = script.replace("  .data :", f"""  .gp_edges : {{ *(.gp.first) . += 65534; *(.gp.last) }}
  _gp = ADDR(.gp_edges) + 0x8000;
  carry_anchor = {anchor};
  .data :""")
    elif profile.linkage == "init-arrays":
        arrays = []
        for name in ("preinit_array", "init_array", "fini_array"):
            arrays.append(f"  .{name} : {{ __{name}_start = .; KEEP(*(SORT_BY_INIT_PRIORITY(.{name}.*))) "
                          f"KEEP(*(.{name})) __{name}_end = .; }}")
        script = script.replace("  .data :", "\n".join(arrays) + "\n  .data :")
    elif profile.tls_blocks:
        # Let LLD align the NOBITS output section using its input alignment.
        tbss_address = "" if version >= 25 else " ALIGN(256)"
        script = script.replace("  .data :", f"""  .tdata ALIGN(256) : {{ *(.tdata*) }}
  __tls_image = ADDR(.tdata);
  .tbss{tbss_address} (NOLOAD) : {{ *(.tbss*) }}
  .data :""")
    elif profile.tls_model:
        script = script.replace("  .data :", "  .tdata : { *(.tdata*) }\n  __tls_image = ADDR(.tdata);\n  .data :")
    if version >= 25 and (profile.linkage in ("callback-table", "init-arrays") or profile.tls_model):
        # PIC callback relocations give .rodata.callbacks a writable input flag.
        # The arrays and TLS precede ordinary data in a separate RELRO load.
        # Start the next PT_LOAD on its own page for the Linux ELF loader.
        boundary = "  .rodata :" if profile.linkage == "callback-table" else "  .data :"
        script = script.replace(boundary, "  . = ALIGN(CONSTANT(MAXPAGESIZE));\n" + boundary)
    old_calc = "*(.text.calc)"
    if fp_upgrade:
        # A 16-bit callee end can change the phase of LLD's instruction fill.
        # Reserve the original input slot with uniform padding in its source layout.
        old_calc = ". = ALIGN(256); *(.text.calc) FILL(0); . = ALIGN(256);"
        script += "\nSECTIONS { .comment 0 : { *(.comment) . = ALIGN(64); } } INSERT AFTER .mdebug.abi32;\n"
    return (script.replace("BASE_ADDRESS", hex(base + (0x100000 if section else 0)))
            .replace("PROGRAM_HEADERS", headers)
            .replace("ENTRY_SEGMENT", ":startup" if headers else "")
            .replace("DATA_SEGMENT", ":data" if headers else "")
            .replace("RESERVE", ". = ADDR(.text) + 0x100;" if profile.shrinking else "")
            .replace("FILL", "=0" if profile.shrinking else "")
            .replace("OLD_CALC", "" if section else old_calc)
            .replace("NEW_CALC", calc if section else ""))


def write(path, body):
    path.write_text(body, encoding="utf-8")


def encode(path, data):
    write(path, json.dumps(data, indent=2, sort_keys=True) + "\n")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(args, *, error=None, expected=0, source=None, cwd=None, env=None):
    result = subprocess.run(args, input=source, text=True, capture_output=True, timeout=60, cwd=cwd, env=env)
    if error is None:
        passed = result.returncode == expected
    else:
        passed = result.returncode != 0 and error in result.stdout + result.stderr
    if not passed:
        raise RuntimeError(f"{args} returned {result.returncode}, expected "
                           f"{error or expected}\n{result.stdout}\n{result.stderr}")


def compile_arithmetic_object(args, build, profile, filename, ir, *, pic=False):
    target = [f"-mcpu={profile.cpu}", f"-target-abi={profile.abi}"]
    features = [] if pic else ["+noabicalls"]
    if profile.isa != "classic":
        features.append("+" + profile.isa)
    run([args.llc, "-filetype=obj", f"-mtriple={profile.triple}", *target, "-mattr=" + ",".join(features),
         "-relocation-model=pic" if pic else "-relocation-model=static", "-o", build / filename, "-"], source=ir)


def assemble_startup(args, build, profile):
    if profile.o32_fp_abi:
        # Assemble with Clang so the startup object carries the same FPR ABI as C.
        run([args.clang, "--target=" + profile.triple, "-march=" + profile.cpu, "-mabi=32",
             "-mno-abicalls", *O32_FP_FLAGS[profile.o32_fp_abi], "-x", "assembler",
             "-c", "-", "-o", build / "start.o"], source=startup(profile))
        return
    target = [f"-mcpu={profile.cpu}", f"-target-abi={profile.abi}"]
    if not profile.c_pic:
        target.append("-mattr=+noabicalls")
    run([args.mc, "-filetype=obj", f"-triple={profile.triple}", *target,
         "-o", build / "start.o", "-"], source=startup(profile))


def c_target_flags(profile):
    abi = {"o32": "32", "n32": "n32", "n64": "64"}[profile.abi]
    addressing = ["-mabicalls", "-fPIC"] if profile.c_pic else ["-mno-abicalls", "-fno-pic"]
    flags = ["--target=" + profile.triple, "-march=" + profile.cpu, "-mabi=" + abi,
             *addressing, "-G0", "-" + profile.optimization, "-ffreestanding", "-fno-stack-protector",
             "-fno-ident", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables"]
    if profile.isa != "classic":
        flags.append("-mips16" if profile.isa == "mips16" else "-mmicromips")
    if profile.o32_fp_abi:
        flags.extend(O32_FP_FLAGS[profile.o32_fp_abi])
    return flags


def build_fp_select_objects(args, build, profile, *, replacement_clang=None):
    sources = FIXTURES / "fp_select"
    entry = replace(profile, isa="classic")
    assemble_startup(args, build, entry)
    compare_flags = ["-DCHECK_FP_CONDITION_MOVES"] if profile.o32_fp_abi else []
    for name, source, target, compiler, extra in (
        ("caller.o", "start.c", entry, args.clang, []),
        ("compare.o", "compare.c", profile, args.clang, []),
        ("calc.o", "calc.c", profile, args.clang, []),
        ("updated.o", "calc.c", profile, replacement_clang or args.clang, ["-DINVERT"]),
    ):
        run([compiler, *c_target_flags(target), *compare_flags, *extra, "-c", sources / source, "-o", build / name])
    return list(FP_INPUTS)


def build_fp_compare_upgrade(old, new, build, profile):
    sources = FIXTURES / "fp_select"
    caller = replace(profile, isa="classic")
    assemble_startup(old, build, caller)
    # r21 cannot emit a double load in microMIPS64/o32. Its compressed
    # original calls a classic C reader. r22 emits the load in the replacement.
    old_flags = ["-DUSE_CLASSIC_FP_LOAD"] if profile.gp64_o32 and profile.isa == "micromips" else []
    run([old.clang, *c_target_flags(caller), *old_flags, "-c", sources / "upgrade_start.c", "-o", build / "caller.o"])
    flags = c_target_flags(profile)
    run([old.clang, *flags, *old_flags, "-c", sources / "upgrade_calc.c", "-o", build / "calc.o"])
    run([new.clang, *flags, "-DNEW_CALLEE", "-c", sources / "upgrade_calc.c", "-o", build / "updated.o"])
    features = ["+micromips"] if profile.isa == "micromips" else []
    if profile.o32_fp_abi != "fpxx":
        features.append("+fp64")
    attributes = ["--mattr=" + ",".join(features)] if features else []
    assembly = subprocess.check_output([new.objdump, "-d", "--disassemble-symbols=calc", "--mcpu=" + profile.cpu,
                                        *attributes, build / "updated.o"], text=True, timeout=60).split()
    if "c.olt.s" not in assembly or "movt.d" not in assembly:
        raise ValueError(f"{profile.name}: replacement lacks the expected floating-point compare and move")
    return FP_UPGRADE_INPUTS


def build_entry_stack_objects(args, build, profile):
    sources = FIXTURES / "entry_stack"
    flags = c_target_flags(profile)
    for name, source, extra in (("start.o", "start.S", [f"-DEXIT_NR={profile.exit_nr}"]),
                                ("caller.o", "check.c", []),
                                ("calc.o", "calc.c", ["-DBIAS=41"]),
                                ("updated.o", "calc.c", ["-DBIAS=73"])):
        run([args.clang, *flags, *extra, "-c", sources / source, "-o", build / name])
    return ["start.o", "caller.o", "calc.o"]


def build_c_call_objects(args, build, profile, replacement_clang=None, replacement_flags=(), *, size_loop=False):
    sources = FIXTURES / "c_abi"
    flags = c_target_flags(profile)
    if profile.large_frame:
        flags.append("-DCHECK_LARGE_FRAME")
    if size_loop:
        flags.append("-DCHECK_SIZE_LOOP")
    if profile.saved_assembly:
        flags.extend(SAVED_ASSEMBLY_FLAGS)
    assemble_startup(args, build, profile)
    caller_flags = ["-D_start=run_calls"] if profile.c_pic else []
    run([args.clang, *flags, *caller_flags, "-c", sources / "start.c", "-o", build / "caller.o"])
    run([args.clang, *flags, "-DREVISION=7", "-c", sources / "calc.c", "-o", build / "calc.o"])
    run([replacement_clang or args.clang, *flags, *replacement_flags, "-DREVISION=5", "-c", sources / "calc.c",
         "-o", build / "updated.o"])
    return ["caller.o", "start.o", "calc.o"]


def build_arithmetic_objects(args, build, profile):
    assemble_startup(args, build, profile)
    compile_arithmetic_object(args, build, profile, "calc.o", calculator(profile, False))
    compile_arithmetic_object(args, build, profile, "updated.o", calculator(profile, True))
    if profile.entry_alias:
        return ["start.o", "calc.o"]
    if not profile.dwarf_version:
        compile_arithmetic_object(args, build, profile, "grown.o", GROWING_CALC)
    objects = ["start.o"]
    if profile.isa == "mips16":
        compile_arithmetic_object(args, build, profile, "invoke.o", MIPS16_CALLER)
        objects.append("invoke.o")
        if profile.compressed_entry:
            compile_arithmetic_object(args, build, profile, "entry.o", MIPS16_ENTRY)
            objects.append("entry.o")
    objects.append("calc.o")
    return objects


def check_mixed_float_abis(args, builds, products):
    for abi in ABIS:
        for little in (False, True):
            hard = Profile(abi, little, linkage="pic-hard").name
            soft = Profile(abi, little, linkage="pic-soft").name
            build = builds / hard
            manifest = json.loads((build / "manifest.json").read_text())
            shutil.copyfile(builds / soft / "updated.o", build / "soft.o")
            path = build / "mixed.json"
            encode(path, {**manifest, "replacement": "soft.o"})
            previous = build / "prior-output.elf"
            previous.write_bytes(b"existing product\n")
            for mode in MODES:
                run([args.neverd, "patch", products / hard / "original.elf", f"--relink={path}",
                     f"--linker-path={args.lld}", f"--mode={mode}", "-o", previous],
                    error="incompatible with target floating point ABI")
                if previous.read_bytes() != b"existing product\n":
                    raise ValueError(f"{hard}: incompatible {mode} replacement changed the prior output")


def build_upgrade_objects(old, new, build, out, profile, partial, archive_tool=None):
    inputs = build / "inputs" if partial else build
    inputs.mkdir(exist_ok=True)
    assemble_startup(old, inputs, profile)
    if not partial:
        compile_arithmetic_object(old, inputs, profile, "calc.o", calculator(profile, False))
        compile_arithmetic_object(new, inputs, profile, "updated.o", calculator(profile, True))
        return ["start.o", "calc.o"]

    callers = [inputs / "start.o"]
    helper = (FIXTURES / "group_helper.ll").read_text()
    for role, choice in (("left", "0"), ("right", "3")):
        filename = role + ".o"
        ir = helper.replace("SIDE", role).replace("CHOICE", choice)
        compile_arithmetic_object(old, inputs, profile, filename, ir)
        callers.append(inputs / filename)
    calc = (FIXTURES / "group_calc.ll").read_text()
    versions = ((old, "calc.o", "updated.o", "1"), (new, "updated.o", "calc.o", "5"))
    for tools, name, _, adjust in versions:
        compile_arithmetic_object(tools, inputs, profile, name, calc.replace("ADJUST", adjust), pic=partial == "pic")
    if archive_tool:
        unused = (FIXTURES / "archive_unused.ll").read_text()
        compile_arithmetic_object(old, inputs, profile, "unused.o", unused)
    for tools, name, alternate, _ in versions:
        selected = inputs / name
        if archive_tool:
            # Both versions define calc. LLD should pull the first definition
            # and leave the unreferenced member with its unresolved call behind.
            explicit = inputs / (name + ".explicit")
            run([tools.lld, "-r", "-o", explicit, *callers, selected])
            archive = inputs / (name + ".a")
            run([archive_tool, "--format=gnu", "rcsD", archive, selected, inputs / alternate, inputs / "unused.o"])
            selected = archive
        run([tools.lld, "-r", "-o", build / name, *callers, selected])
        if archive_tool and digest(build / name) != digest(explicit):
            raise ValueError(f"{profile.name}: archive member selection changed {name}")
        shutil.copyfile(build / name, out / name)
    return ["calc.o"]


def check_partial_link_order(neverd, old_lld, new_lld, manifest, out):
    build = manifest.parent
    inputs = build / "inputs"
    other = build / "other-order"
    other.mkdir()
    # Use the same original objects and LLD, but select the other weak definition.
    run([old_lld, "-r", "-o", other / "calc.o", inputs / "start.o", inputs / "right.o",
         inputs / "left.o", inputs / "calc.o"])
    original = other / "original.elf"
    run([old_lld, "-static", "-T", build / "base.ld", "-o", original, other / "calc.o"])
    for mode in MODES:
        target = out / f"{mode}.elf"
        previous = digest(target)
        run([neverd, "patch", original, f"--relink={manifest}", f"--mode={mode}",
             f"--original-linker-path={old_lld}", f"--linker-path={new_lld}", "-o", target],
            error="do not reproduce")
        if digest(target) != previous:
            raise ValueError(f"{build.name}: mismatched input order changed the {mode} output")


def c_call_upgrade_profiles(suite, version=PRODUCT_VERSION):
    if suite == "fp-select-upgrade":
        return [p for p in profiles(25) if p.fp_select]
    if suite == "o32-fp-compare-upgrade":
        return [p for p in profiles(23 if version >= 24 else 22) if p.o32_fp_abi]
    if suite == "c-call-upgrade-pic":
        return [p for p in profiles(17) if p.c_pic and not p.saved_assembly]
    # r16 also supports direct MIPS16 objects for this cross-unit C caller.
    return [p for p in profiles(13) if p.c_call and (suite == "c-call-upgrade-saved" or p.isa != "mips16")]


def reserve_callee_slot(tools, build, profile):
    # The original callee is the last code input. Shortening its input
    # section also shortens PT_LOAD and changes the linker's trailing fill.
    sections = subprocess.check_output([tools.readobj, "--elf-output-style=JSON", "--sections", build / "calc.o"],
                                       text=True, timeout=60)
    size, = (item["Section"]["Size"] for item in json.loads(sections)[0]["Sections"]
             if item["Section"]["Name"]["Name"] == ".text.calc")
    replacement = build / "updated-slot.o"
    if profile.c_pic:
        # The saved assembly has already ended calc and recorded its symbol size.
        # Reserving its input section here preserves the original PIC symbol flags.
        source = (build / "calc.s").read_text()
        source += f'\n.pushsection .text.calc,"ax",@progbits\n.org {size}, 0\n.popsection\n'
        run([tools.mc, "-filetype=obj", "-triple=" + profile.triple, "-mcpu=" + profile.cpu,
             "-target-abi=" + profile.abi, "-mattr=+" + profile.isa, "--position-independent",
             "-o", replacement, "-"], source=source)
        return replacement
    nop = "0x00650065" if profile.little else "0x65006500"
    layout = build / "callee-slot.ld"
    write(layout, f"SECTIONS {{ .text.calc : {{ *(.text.calc) . = MAX(., {size}); }} ={nop} }}\n")
    run([tools.lld, "-r", "-T", layout, "-o", replacement, build / "updated.o"])
    return replacement


def tools_in(directory):
    suffix = ".exe" if (directory / "ld.lld.exe").is_file() else ""
    return argparse.Namespace(clang=directory / ("clang" + suffix), mc=directory / ("llvm-mc" + suffix),
                              llc=directory / ("llc" + suffix), lld=directory / ("ld.lld" + suffix),
                              readobj=directory / ("llvm-readobj" + suffix), objdump=directory / ("llvm-objdump" + suffix))


def qualify_upgrade(args):
    """Reproduce a prior fork release's ELF and link the replacement with the current one."""
    old, new = tools_in(args.original_tools.resolve()), tools_in(args.tools.resolve())
    root = args.root.resolve()
    root.mkdir(parents=True, exist_ok=True)
    if args.second_updates:
        qualify_cross_release_second_updates(old, new, args.neverd, root)
        return
    results, object_hashes = {}, {}
    suite = C_CALL_UPGRADES.get(args.c_calls)
    fp_upgrade = args.c_calls == "fp-compare"
    saved_replacement = args.c_calls in ("saved-replacement", "pic-saved-replacement")
    cases = c_call_upgrade_profiles(suite) if suite else profiles(1)
    with tempfile.TemporaryDirectory(prefix="mips upgrade ") as temp:
        for profile in cases:
            build = Path(temp) / profile.name
            out = root / profile.name
            build.mkdir()
            out.mkdir(exist_ok=True)
            if fp_upgrade:
                objects = build_fp_compare_upgrade(old, new, build, profile)
            elif args.c_calls == "fp-select":
                objects = build_fp_select_objects(old, build, profile, replacement_clang=new.clang)
            elif args.c_calls:
                objects = build_c_call_objects(old, build, profile, replacement_clang=new.clang,
                                               replacement_flags=SAVED_ASSEMBLY_FLAGS if saved_replacement else (),
                                               size_loop=profile.c_pic)
            else:
                objects = build_upgrade_objects(old, new, build, out, profile, args.partial_link, args.archive_tool)
            for separate, name in ((False, "base.ld"), (True, "section.ld")):
                write(build / name, layout(profile, separate, split_entry=separate and profile.fp_select,
                                           fp_upgrade=fp_upgrade))
            original = out / "original.elf"
            run([old.lld, "-static", "-T", build / "base.ld", "-o", original, *(build / p for p in objects)])
            manifest = build / "manifest.json"
            inputs = dict(objects=objects, original="calc.o", replacement="updated.o",
                          function="calc", layout="base.ld", section=".calc.update", sectionLayout="section.ld")
            inputs["linuxPageSize"] = 65536
            staged = build / "updated" / "calc.o"
            staged.parent.mkdir()
            for mode in MODES:
                encode(manifest, inputs)
                replacement = build / "updated.o"
                target = out / f"{mode}.elf"
                target.write_bytes(b"prior product\n")
                command = [args.neverd, "patch", original, f"--relink={manifest}", f"--mode={mode}",
                           f"--linker-path={new.lld}", "-o", target]
                # The original linker version is part of the complete file.
                run(command, error="do not reproduce")
                if target.read_bytes() != b"prior product\n":
                    raise ValueError(f"{profile.name}: failed upgrade changed {mode} output")
                command.append(f"--original-linker-path={old.lld}")
                reserve = profile.isa != "classic" if profile.c_pic else profile.isa == "mips16"
                if saved_replacement and reserve and mode == "inplace":
                    if not profile.c_pic:
                        run(command, error="inplace relink changed the entry or load layout")
                        if target.read_bytes() != b"prior product\n":
                            raise ValueError(f"{profile.name}: rejected load layout changed the output")
                    replacement = reserve_callee_slot(new, build, profile)
                    encode(manifest, {**inputs, "replacement": replacement.name})
                run(command)
                shutil.copyfile(replacement, staged)
                script = build / ("section.ld" if mode == "section" else "base.ld")
                reference = build / "reference.elf"
                run([new.lld, "-static", "-T", script, "-o", reference,
                     *(staged if p == "calc.o" else build / p for p in objects)])
                if reference.read_bytes() != target.read_bytes():
                    raise ValueError(f"{profile.name}: {mode} differs from the new linker's output")
            if args.partial_link:
                check_partial_link_order(args.neverd, old.lld, new.lld, manifest, out)
            if not results:
                target = out / "inplace.elf"
                previous = digest(target)
                relink = [f"--relink={manifest}", f"--linker-path={new.lld}", "--mode=inplace"]
                missing = "neverd-test-missing-original-linker"
                # A missing --relink is an argument error even for an input
                # that cannot start an analysis session.
                for source, flags, error in (
                    (manifest, [f"--linker-path={new.lld}"], "--linker-path requires --relink"),
                    (manifest, [f"--original-linker-path={old.lld}"], "--original-linker-path requires --relink"),
                    (original, [*relink, "--original-linker-path="], "--original-linker-path requires an ELF linker"),
                    (original, [*relink, f"--original-linker-path={missing}"], missing),
                ):
                    run([args.neverd, "patch", source, "-o", target, *flags], error=error)
                    if digest(target) != previous:
                        raise ValueError(f"{profile.name}: rejected linker option changed the prior output")
                if fp_upgrade:
                    # The fork's Clang version query exits successfully without writing an ELF.
                    version_only = dict(os.environ, CCC_OVERRIDE_OPTIONS="+--version")
                    for mode in MODES:
                        target = out / f"{mode}.elf"
                        previous = digest(target)
                        run([args.neverd, "patch", original, f"--relink={manifest}", f"--mode={mode}",
                             f"--original-linker-path={old.lld}", f"--linker-path={new.clang}", "-o", target],
                            error="image.elf", env=version_only)
                        if digest(target) != previous:
                            raise ValueError(f"{profile.name}: missing linker output replaced the {mode} product")
            results[profile.name] = {case: digest(out / f"{case}.elf") for case in ("original", *MODES)}
            if profile.c_pic or profile.o32_fp_abi:
                object_hashes[profile.name] = save_profile_objects(build, out, profile, fp_inputs=objects)
    # Existing upgrade archives use the original six-profile format.
    products = ({"version": PRODUCT_VERSION, "suite": suite, "profiles": results, "objects": object_hashes}
                if suite else results)
    encode(root / "products.json", products)
    print(f"Relinked {len(results)} original-release programs with the new linker in both modes")


def qualify_second_updates(args, build, out, profile, manifest, patch, *, static_pie=False):
    # The first update replaced calc.o under its original basename. Reproduce
    # that entire executable before changing the function a second time.
    current = build / "first" / "calc.o"
    current.parent.mkdir()
    shutil.copyfile(build / "updated.o", current)
    third = "third.o"
    compile_arithmetic_object(args, build, profile, third, CALC.replace("ADJUST", "11"), pic=static_pie)
    objects = [current.relative_to(build).as_posix() if name == manifest["original"] else name
               for name in manifest["objects"]]
    newest = [build / (third if name == manifest["original"] else name) for name in manifest["objects"]]
    layouts = {"inplace": ("base.ld", ".text"), "section": ("section.ld", ".calc.update")}
    references = {}
    link_flags = STATIC_PIE_LINK_FLAGS if static_pie else ("-static",)
    for script, _ in layouts.values():
        reference = build / "reference.elf"
        run([args.lld, *link_flags, "-T", build / script, "-o", reference, *newest])
        references[script] = digest(reference)
    results = {}
    for first in MODES:
        previous = out / f"{first}.elf"
        old_script = layouts[first][0]
        moved_script, moved_section = layouts["inplace" if first == "section" else "section"]
        second_manifest = {**manifest, "objects": objects, "original": current.relative_to(build).as_posix(),
                           "replacement": third, "layout": old_script,
                           "sectionLayout": moved_script, "section": moved_section}
        for mode in MODES:
            key = f"after-{first}-{mode}"
            output = out / f"{key}.elf"
            encode(build / "manifest.json", second_manifest)
            patch(mode, output, input_elf=previous)
            expected = references[old_script if mode == "inplace" else moved_script]
            if digest(output) != expected:
                raise ValueError(f"{profile.name}: {key} differs from the independent second link")
            previous_mode = stat.S_IMODE(output.stat().st_mode)
            for stale in ({"objects": manifest["objects"], "original": manifest["original"]},
                          {"layout": moved_script}):
                encode(build / "manifest.json", {**second_manifest, **stale})
                patch(mode, output, input_elf=previous, error="do not reproduce the input ELF")
                if digest(output) != expected or stat.S_IMODE(output.stat().st_mode) != previous_mode:
                    raise ValueError(f"{profile.name}: stale link inputs replaced the {key} output")
            results[key] = expected
    return results


def qualify_cross_release_second_updates(old, new, neverd, root):
    results = {}
    with tempfile.TemporaryDirectory(prefix="mips repeat upgrade ") as temp:
        for profile in profiles(1):
            build = Path(temp) / profile.name
            out = root / profile.name
            build.mkdir()
            out.mkdir(exist_ok=True)
            objects = build_upgrade_objects(old, old, build, out, profile, None)
            for separate, script in ((False, "base.ld"), (True, "section.ld")):
                write(build / script, layout(profile, separate))
            manifest = dict(objects=objects, original="calc.o", replacement="updated.o",
                            function="calc", layout="base.ld", sectionLayout="section.ld",
                            section=".calc.update", linuxPageSize=65536)
            path = build / "manifest.json"
            encode(path, manifest)
            original = out / "original.elf"
            run([old.lld, "-static", "-T", build / "base.ld", "-o", original,
                 *(build / obj for obj in objects)])
            # Reproduce the earlier release's two first updates. CI verifies
            # their whole-file hashes against that release's published ELFs.
            for mode in MODES:
                run([neverd, "patch", original, f"--relink={path}", f"--linker-path={old.lld}",
                     f"--mode={mode}", "-o", out / f"{mode}.elf"])

            def patch(mode, output, *, input_elf, error=None):
                run([neverd, "patch", input_elf, f"--relink={path}", f"--original-linker-path={old.lld}",
                     f"--linker-path={new.lld}", f"--mode={mode}", "-o", output], error=error)

            row = {role: digest(out / f"{role}.elf") for role in ("original", *MODES)}
            row.update(qualify_second_updates(new, build, out, profile, manifest, patch))
            results[profile.name] = row
    encode(root / "products.json", dict(version=PRODUCT_VERSION, suite="second-update-upgrade",
                                        profiles=results, objects={}))


def qualify_publication_retry(build, original, expected, patch):
    with tempfile.TemporaryDirectory(dir=build) as scratch:
        directory = Path(scratch)
        output = directory / "current.elf"
        for mode in MODES:
            # A normal Windows reader denies delete sharing. POSIX permits renaming
            # an open file, so use a nonempty destination directory to reach the
            # same failure after the linker and product checks have succeeded.
            if os.name == "nt":
                previous = output
            else:
                output.mkdir()
                previous = output / "previous.elf"
            shutil.copyfile(original, previous)
            with previous.open("rb") as held:
                patch(mode, output, error=f"cannot atomically replace output {output} with ")
                if (hashlib.sha256(held.read()).hexdigest() != expected["original"]
                        or digest(previous) != expected["original"]):
                    raise ValueError(f"{mode}: a refused publication changed the previous ELF")
            if set(directory.iterdir()) != {output}:
                raise ValueError(f"{mode}: a refused publication left a temporary output")
            if previous != output:
                previous.unlink()
                output.rmdir()
            patch(mode, output)
            if digest(output) != expected[mode] or set(directory.iterdir()) != {output}:
                raise ValueError(f"{mode}: retry did not publish the expected ELF cleanly")
            output.unlink()


def qualify_republished_input(neverd, lld, directory, out, expected):
    # Publish the next build at the original name after the CLI has opened it.
    wrapper = directory / "publish-next-build"
    write(wrapper, '#!/bin/sh\nset -e\nmv "$NEXT_BUILD" "$ACTIVE_BUILD"\nexec "$FORK_LLD" "$@"\n')
    wrapper.chmod(0o755)
    active = directory / "current build.elf"
    pending = directory / "next build.elf"
    result = directory / "relinked.elf"
    env = dict(os.environ, ACTIVE_BUILD=str(active.resolve()), NEXT_BUILD=str(pending.resolve()), FORK_LLD=str(lld))
    for mode in MODES:
        shutil.copyfile(out / "original.elf", active)
        active.chmod(0o751)
        shutil.copyfile(out / f"{mode}.elf", pending)
        pending.chmod(0o644)
        run([neverd, "patch", active.name, "--relink=manifest.json", f"--original-linker-path={wrapper.resolve()}",
             f"--linker-path={lld}", f"--mode={mode}", "-o", result.name], cwd=directory, env=env)
        if digest(active) != expected[mode] or stat.S_IMODE(active.stat().st_mode) != 0o644:
            raise ValueError(f"{mode} fixture did not publish its next build")
        if digest(result) != expected[mode] or stat.S_IMODE(result.stat().st_mode) != 0o751:
            raise ValueError(f"{mode} output differs from the link or permissions of the opened input")
        result.replace(out / f"{mode}.elf")


def qualify_named_inputs(args, build, out, profile, expected):
    start, selected, replacement = "startup/unit.o", "../objects/unit.o", "rebuilt/unit.o"
    lld = Path(shutil.which(str(args.lld)) or args.lld).absolute()
    neverd = Path(shutil.which(str(args.neverd)) or args.neverd).absolute()
    with tempfile.TemporaryDirectory(dir=out) as replay:
        directory = Path(replay) / "project"
        directory.mkdir()
        for name, source in ((start, "start.o"), (selected, "calc.o"), (replacement, "updated.o")):
            (directory / name).parent.mkdir()
            shutil.copyfile(build / source, directory / name)
        for mode, script in (("inplace", "base.ld"), ("section", "section.ld")):
            body = layout(profile, mode == "section")
            write(directory / script, body.replace("*(.text.start)", f'"{start}"(.text.start)')
                  .replace("*(.text.calc)", f'"{selected}"(.text.calc)'))
        manifest = directory / "manifest.json"
        encode(manifest, dict(objects=[start, selected], original=selected, replacement=replacement,
                              function="calc", layout="base.ld", sectionLayout="section.ld", section=".calc.update"))
        # Link from the recorded directory with the actual object arguments.
        # The updated object occupies the original argument in each direct link.
        reference = directory / "reference.elf"
        for case, source in (("original", "calc.o"), ("inplace", "updated.o"), ("section", "updated.o")):
            shutil.copyfile(build / source, directory / selected)
            script = "section.ld" if case == "section" else "base.ld"
            run([lld, "-static", "-T", script, "-o", reference, start, selected], cwd=directory)
            if digest(reference) != expected[case]:
                raise ValueError(f"{profile.name}: {case} direct link with named inputs differs")
        shutil.copyfile(build / "calc.o", directory / selected)
        inputs = [directory / name for name in (start, selected, replacement, "base.ld", "section.ld", "manifest.json")]
        for path in inputs:
            path.chmod(0o444)
        def input_state():
            return [(digest(path), stat.S_IMODE(path.stat().st_mode)) for path in inputs]

        before = input_state()
        (directory / "temporary").mkdir()
        env = dict(os.environ, TMPDIR="temporary", TMP="temporary", TEMP="temporary")
        same = directory / "更新 app.elf"
        retained = directory / "retained.elf"
        for mode in MODES:
            shutil.copyfile(out / "original.elf", same)
            same.chmod(0o751)
            retained.hardlink_to(same)
            permissions = stat.S_IMODE(same.stat().st_mode)
            for error in (None, "do not reproduce"):
                run([neverd, "patch", same.name, "--relink=manifest.json", f"--linker-path={lld}",
                     f"--mode={mode}", "-o", same.name], error=error, cwd=directory, env=env)
                if digest(same) != expected[mode] or stat.S_IMODE(same.stat().st_mode) != permissions:
                    raise ValueError(f"{profile.name}: {mode} same-path bytes or permissions changed")
                if digest(retained) != expected["original"] or stat.S_IMODE(retained.stat().st_mode) != permissions:
                    raise ValueError(f"{profile.name}: {mode} changed the retained hard link")
            same.replace(out / f"{mode}.elf")
            retained.unlink()
        # A default-linker invocation starts in the caller's directory, then
        # runs LLD in the private copy of the original link inputs.
        if profile == Profile(profile.abi, profile.little) and lld.name in ("ld.lld", "ld.lld.exe"):
            caller = Path(replay).resolve() / "调用 cwd"
            caller.mkdir()
            search_dirs = [str(lld.parent)]
            if caller.drive == lld.drive:
                search_dirs.append(os.path.relpath(lld.parent, caller))
            if os.name == "posix" and profile == Profile("o32", False):
                # The directory before ".." is a symlink. Keep the executable's
                # name and resolve its parent from the caller's directory.
                installation = Path(replay) / "tool install"
                (installation / "entry").mkdir(parents=True)
                (installation / "bin").mkdir()
                (installation / "bin" / lld.name).symlink_to(lld)
                (caller / "tools").symlink_to(installation / "entry", target_is_directory=True)
                search_dir = "tools/../bin"
                # A relative lookup may fit the OS limit even when prefixing
                # the working directory would make the executable path too long.
                limit = os.pathconf(caller, "PC_PATH_MAX")
                if limit > 0:
                    padding = (limit - len(os.fsencode(search_dir + "/" + lld.name)) - 1) // 2
                    search_dir = "./" * padding + search_dir
                search_dirs.append(search_dir)
            command = [neverd, "patch", os.path.relpath(out / "original.elf", caller),
                       "--relink=" + os.path.relpath(manifest, caller)]
            result = caller / "更新 app.elf"
            for mode in MODES:
                for linker_dir in search_dirs:
                    result.unlink(missing_ok=True)
                    search = os.pathsep.join((linker_dir, os.environ.get("PATH", "")))
                    run([*command, f"--mode={mode}", "-o", result.name],
                        cwd=caller, env={**os.environ, "PATH": search})
                    if digest(result) != expected[mode]:
                        raise ValueError(f"{profile.name}: default {mode} link differs from the direct link")
                result.replace(out / f"{mode}.elf")
        if os.name == "posix":
            qualify_republished_input(neverd, lld, directory, out, expected)
        if input_state() != before:
            raise ValueError(f"{profile.name}: relink changed a read-only build input")


def check_linux_page_updates(command, manifest_path, manifest, target, expected):
    # The smallest page bounds the program header table. Larger pages can
    # merge load segments that occupy separate pages on a 4 KiB kernel.
    for page_size in (4096, 8192, 16384, 32768, 65536):
        encode(manifest_path, {**manifest, "linuxPageSize": page_size})
        target.unlink(missing_ok=True)
        run(command, cwd=manifest_path.parent)
        if digest(target) != expected:
            raise ValueError(f"{target} differs from its direct link for a {page_size}-byte page")
    for option in ("gcSections", "emitRelocs"):
        if not manifest.get(option):
            continue
        permissions = target.stat().st_mode
        encode(manifest_path, {k: v for k, v in manifest.items() if k != option})
        run(command, cwd=manifest_path.parent, error="original objects and layout do not reproduce the input ELF")
        if digest(target) != expected or target.stat().st_mode != permissions:
            raise ValueError(f"{target} changed after omitting {option}")
        encode(manifest_path, {**manifest, "linuxPageSize": page_size})


def check_linux_page_size(args, build, original, profile, manifest, patch, expected_inplace):
    # These callback segments occupy different 4 KiB pages in one 64 KiB page.
    for separate, name in ((False, "4k.ld"), (True, "4k-section.ld")):
        write(build / name, layout(profile, separate).replace("CONSTANT(MAXPAGESIZE)", "4096"))
    sources = [build / name for name in manifest["objects"]]
    small_original = build / "4k.elf"
    run([args.lld, "-static", "-T", build / "4k.ld", "-o", small_original, *sources])
    small = {**manifest, "layout": "4k.ld", "sectionLayout": "4k-section.ld"}
    path = build / "manifest.json"
    output = build / "page-check.elf"
    reference = build / "direct-page-check.elf"
    for mode in MODES:
        encode(path, {**small, "linuxPageSize": 4096})
        patch(mode, output, input_elf=small_original)
        script = small["sectionLayout" if mode == "section" else "layout"]
        run([args.lld, "-static", "-T", build / script, "-o", reference,
             *(build / ("updated.o" if name == manifest["original"] else name) for name in manifest["objects"])])
        expected = digest(reference)
        if digest(output) != expected:
            raise ValueError(f"{profile.name}: incorrect {mode} link for a 4 KiB Linux page")
        encode(path, small)
        patch(mode, output, input_elf=small_original, error="for linuxPageSize=65536")
        if mode == "section":
            # Also test a valid original and an incompatible replacement layout.
            encode(path, {**manifest, "sectionLayout": small["sectionLayout"]})
            patch(mode, output, input_elf=original, error="for linuxPageSize=65536")
        if digest(output) != expected:
            raise ValueError(f"{profile.name}: page-size rejection changed the {mode} output")

    # The fork's 4 KiB maximum page size also changes PT_LOAD file offsets.
    # These images run on 4 KiB Linux and fault on the tested big-endian
    # Octeon guests with 8 and 32 KiB pages.
    compact = build / "4k-file-offsets.elf"
    run([args.lld, "-static", "-z", "max-page-size=4096", "-T", build / "4k.ld",
         "-o", compact, *sources])
    prior = b"previous output\n"
    for page in (8192, 32768):
        encode(path, {**manifest, "sectionLayout": small["sectionLayout"], "linuxPageSize": page})
        output.write_bytes(prior)
        output.chmod(0o751)
        permissions = stat.S_IMODE(output.stat().st_mode)
        for mode, source, error in (("section", compact, "has incongruent file offset"),
                                    ("inplace", compact, "has incongruent file offset"),
                                    ("section", original, "PT_LOAD pages overlap")):
            patch(mode, output, input_elf=source, error=error)
            if output.read_bytes() != prior or stat.S_IMODE(output.stat().st_mode) != permissions:
                raise ValueError(f"{profile.name}: {page}-byte rejection changed the {mode} destination")
        patch("inplace", output, input_elf=original)
        if digest(output) != expected_inplace:
            raise ValueError(f"{profile.name}: {page}-byte inplace link did not preserve the original layout")
    encode(path, manifest)


def check_linux_program_layouts(args, build, profile, manifest, patch):
    base = 0x120000000 if profile.high_address else 0x400000
    zero = base + 0x35120
    script = (FIXTURES / "callback_bss.ld.in").read_text()
    script = script.replace("BASE_ADDRESS", hex(base)).replace("BSS_ADDRESS", hex(zero))
    base_script = script.replace("ORIGINAL_CALC", "*(.text.calc)").replace("REPLACEMENT_SECTION", "")
    replacement = ".calc.update ALIGN(0x1000) : { *(.text.calc) } :text"
    section_script = script.replace("ORIGINAL_CALC", "").replace("REPLACEMENT_SECTION", replacement)
    write(build / "bss.ld", base_script)
    write(build / "bss-section.ld", section_script)
    path = build / "manifest.json"
    bss = {**manifest, "layout": "bss.ld", "sectionLayout": "bss-section.ld", "linuxPageSize": 65536}
    encode(path, bss)
    sources = [build / name for name in manifest["objects"]]
    updated = [build / (manifest["replacement"] if name == manifest["original"] else name)
               for name in manifest["objects"]]
    original = build / "bss.elf"
    compact = build / "bss-compact.elf"
    run([args.lld, "-static", "-T", build / "bss.ld", "-o", original, *sources])
    run([args.lld, "-static", "-z", "max-page-size=4096", "-T", build / "bss.ld", "-o", compact, *sources])
    output = build / "bss-update.elf"
    reference = build / "bss-reference.elf"
    for mode in MODES:
        layout = "bss-section.ld" if mode == "section" else "bss.ld"
        run([args.lld, "-static", "-T", build / layout, "-o", reference, *updated])
        expected = digest(reference)
        patch(mode, output, input_elf=original)
        if digest(output) != expected:
            raise ValueError(f"{profile.name}: {mode} link with an unaligned BSS differs from LLD")
        # Linux 4.19 and 6.1 map the leading file-page fragment even when p_filesz is zero.
        permissions = stat.S_IMODE(output.stat().st_mode)
        patch(mode, output, input_elf=compact, error=f"PT_LOAD at {zero:#x} has incongruent file offset")
        if digest(output) != expected or stat.S_IMODE(output.stat().st_mode) != permissions:
            raise ValueError(f"{profile.name}: BSS layout rejection changed the {mode} output")

    def require_refusal(mode, source, error):
        before = digest(output), stat.S_IMODE(output.stat().st_mode)
        patch(mode, output, input_elf=source, error=error)
        if (digest(output), stat.S_IMODE(output.stat().st_mode)) != before:
            raise ValueError(f"{profile.name}: rejected {mode} layout changed its destination")

    readonly = "zero PT_LOAD FLAGS(4)"
    write(build / "ro.ld", base_script.replace("zero PT_LOAD FLAGS(6)", readonly))
    write(build / "ro-section.ld", section_script.replace("zero PT_LOAD FLAGS(6)", readonly))
    encode(path, {**bss, "sectionLayout": "ro-section.ld"})
    require_refusal("section", original, "read-only final PT_LOAD")
    run([args.lld, "-static", "-T", build / "ro.ld", "-o", compact, *sources])
    encode(path, {**bss, "layout": "ro.ld"})
    for mode in MODES:
        require_refusal(mode, compact, "read-only final PT_LOAD")

    # An aligned BSS has no partial file page. An interior read-only BSS
    # can share its zero-filled file padding with the end of its own load.
    for interior in (False, True):
        for name, text in (("valid-ro.ld", base_script), ("valid-ro-section.ld", section_script)):
            text = text.replace("zero PT_LOAD FLAGS(6)", readonly)
            if interior:
                text = text.replace(readonly + ";", readonly + "; final PT_LOAD FLAGS(4);")
                text = text[:text.rindex("}")] + f"  .final {base + 0x50000:#x} : {{ LONG(1) }} :final\n}}\n"
            else:
                text = text.replace(hex(zero), hex(base + 0x40000))
            write(build / name, text)
        valid = {**bss, "layout": "valid-ro.ld", "sectionLayout": "valid-ro-section.ld"}
        encode(path, valid)
        run([args.lld, "-static", "-T", build / valid["layout"], "-o", compact, *sources])
        for mode in MODES:
            patch(mode, output, input_elf=compact)
            layout = valid["sectionLayout" if mode == "section" else "layout"]
            run([args.lld, "-static", "-T", build / layout, "-o", reference, *updated])
            if digest(output) != digest(reference):
                raise ValueError(f"{profile.name}: valid read-only {mode} layout differs from LLD")

    # Linux bounds the entire table, including PT_NULL, by the guest page size.
    # LLD adds MIPS-specific headers to the ones named in the script.
    with original.open("rb") as stream:
        stream.seek(54 if profile.abi == "n64" else 42)  # e_phentsize, e_phnum
        entry_size, headers = struct.unpack("<HH" if profile.little else ">HH", stream.read(4))
    padding = "".join(f"pad{i} PT_NULL;\n" for i in range(4096 // entry_size - headers))
    for name, text in (("limit.ld", base_script), ("limit-section.ld", section_script)):
        write(build / name, text.replace("PHDRS {", "PHDRS {\n" + padding))
        write(build / ("extra-" + name), text.replace("PHDRS {", "PHDRS {\nextra PT_NULL;\n" + padding))
    limit = {**bss, "layout": "limit.ld", "sectionLayout": "limit-section.ld", "linuxPageSize": 4096}
    run([args.lld, "-static", "-T", build / "limit.ld", "-o", original, *sources])
    run([args.lld, "-static", "-T", build / "extra-limit.ld", "-o", compact, *sources])
    for mode in MODES:
        encode(path, limit)
        patch(mode, output, input_elf=original)
        layout = limit["sectionLayout" if mode == "section" else "layout"]
        run([args.lld, "-static", "-T", build / layout, "-o", reference, *updated])
        if digest(output) != digest(reference):
            raise ValueError(f"{profile.name}: {mode} link at the program header limit differs from LLD")
        encode(path, {**limit, "layout": "extra-limit.ld"})
        require_refusal(mode, compact, "program header table exceeds linuxPageSize=4096")
    encode(path, {**limit, "sectionLayout": "extra-limit-section.ld"})
    require_refusal("section", original, "program header table exceeds linuxPageSize=4096")
    encode(path, manifest)


def check_linux_entry_headers(build, profile, manifest, patch, expected):
    path = build / "manifest.json"
    linux = {**manifest, "linuxPageSize": 65536}
    encode(path, linux)
    output = build / "entry-headers.elf"
    for mode in MODES:
        patch(mode, output)
        if digest(output) != expected[mode]:
            raise ValueError(f"{profile.name}: {mode} changed the entry-stack executable")

    # This startup reads the complete table from the AT_PHDR auxiliary entry.
    script = layout(profile, True).replace(" FILEHDR PHDRS", "")
    write(build / "omit-headers.ld", script)
    encode(path, {**linux, "sectionLayout": "omit-headers.ld"})
    previous = digest(output)
    permissions = stat.S_IMODE(output.stat().st_mode)
    patch("section", output, error="removed the readable Linux AT_PHDR mapping")
    if digest(output) != previous or stat.S_IMODE(output.stat().st_mode) != permissions:
        raise ValueError(f"{profile.name}: losing AT_PHDR changed the existing output")
    encode(path, manifest)


def save_profile_objects(build, out, profile, *, fp_inputs=FP_INPUTS):
    names = ["caller.o", "calc.o"]
    if profile.o32_fp_abi:
        names = [*fp_inputs, "updated.o"]
    elif profile.linkage == "entry-stack":
        names.append("start.o")
    if profile.c_pic or profile.linkage in ("relocation-bounds", "branch-slots", "entry-stack"):
        names.append("updated.o")
    hashes = {}
    for name in names:
        shutil.copyfile(build / name, out / name)
        hashes[name] = digest(out / name)
    return hashes


def qualify(args):
    root = args.root.resolve()
    root.mkdir(parents=True, exist_ok=True)
    # Existing IR-only tool installations can still produce and replay v12 products.
    version = PRODUCT_VERSION if args.clang else 12
    results, object_hashes, live_programs = {}, {}, {}
    with tempfile.TemporaryDirectory(prefix="mips relink ") as temp:
        for profile in profiles(version):
            name = profile.name
            out = root / name
            out.mkdir(exist_ok=True)
            build = Path(temp) / name
            build.mkdir()
            if profile.fp_select:
                objects = build_fp_select_objects(args, build, profile)
            elif profile.c_call:
                size_loop = not profile.large_frame and profile.optimization in ("O2", "Os")
                objects = build_c_call_objects(args, build, profile, size_loop=size_loop)
            elif profile.linkage == "entry-stack":
                objects = build_entry_stack_objects(args, build, profile)
            elif profile.linkage:
                objects = build_linkage_objects(args, build, profile, run)
            else:
                objects = build_arithmetic_objects(args, build, profile)
            write(build / "base.ld", layout(profile, False, version=version))
            section_layout = layout(profile, True, split_entry=profile.fp_select, version=version)
            write(build / "section.ld", section_layout)
            write(build / "wrong-entry.ld", section_layout.replace("ENTRY(_start)", "ENTRY(calc)"))
            original = out / "original.elf"
            run([args.lld, "-static", "-T", build / "base.ld", "-o", original,
                 *(build / obj for obj in objects)])
            manifest = dict(objects=objects, original="calc.o",
                            replacement="updated.o", function="calc", layout="base.ld",
                            section=".calc.update", sectionLayout="section.ld")
            if version >= 25:
                manifest["linuxPageSize"] = 65536
            manifest_path = build / "manifest.json"
            encode(manifest_path, manifest)
            options = [f"--relink={manifest_path}", f"--linker-path={args.lld}"]

            def patch(mode, output, *, input_elf=original, error=None):
                run([args.neverd, "patch", input_elf, *options, f"--mode={mode}", "-o", output],
                    error=error)

            for mode in MODES:
                patch(mode, out / f"{mode}.elf")
                if (profile.c_call or profile.entry_alias or profile.dwarf_version or profile.tls_model
                        or (profile.isa == "mips16" and profile.release == 1)
                        or profile.linkage in ("init-arrays", "large-segments", "callback-table",
                                               "relocation-bounds", "branch-slots", "entry-stack")):
                    reference = build / "reference.elf"
                    script = build / ("section.ld" if mode == "section" else "base.ld")
                    run([args.lld, "-static", "-T", script, "-o", reference,
                         *(build / ("updated.o" if obj == manifest["original"] else obj) for obj in objects)])
                    if digest(reference) != digest(out / f"{mode}.elf"):
                        raise ValueError(f"{name}: {mode} output differs from the direct link")
            results[name] = {case: digest(out / f"{case}.elf") for case in ("original", *MODES)}
            if profile == Profile(profile.abi, profile.little):
                qualify_publication_retry(build, original, results[name], patch)
            if version >= 25 and profile.linkage == "entry-stack":
                check_linux_entry_headers(build, profile, manifest, patch, results[name])
            if version >= 25 and profile.linkage == "callback-table":
                check_linux_page_size(args, build, original, profile, manifest, patch, results[name]["inplace"])
                check_linux_program_layouts(args, build, profile, manifest, patch)
            if profile.linkage == "relocation-bounds":
                for obj, offset in (("below.o", -32769), ("above.o", 32768)):
                    encode(manifest_path, {**manifest, "replacement": obj})
                    for mode in MODES:
                        target = out / f"{mode}.elf"
                        patch(mode, target, error=f"out of range: {offset} is not in [-32768, 32767]")
                        if digest(target) != results[name][mode]:
                            raise ValueError(f"{name}: GP offset {offset} changed the {mode} output")
            if profile.linkage or profile.c_pic or profile.o32_fp_abi:
                object_hashes[name] = save_profile_objects(build, out, profile)
                continue
            if profile.c_call or profile.dwarf_version or profile.entry_alias:
                continue
            split = layout(profile, True, split_entry=True)
            write(build / "grown.ld", split)
            encode(manifest_path, {**manifest, "replacement": "grown.o", "sectionLayout": "grown.ld"})
            patch("section", out / "section-grown.elf")
            results[name]["section-grown"] = digest(out / "section-grown.elf")
            if profile == Profile(profile.abi, profile.little):
                results[name].update(qualify_second_updates(args, build, out, profile, manifest, patch))
                if args.live_programs:
                    from mips_relink_live import qualify_live_programs
                    live_programs[name] = qualify_live_programs(args, build, profile, manifest)

            sentinel = build / "prior output"
            sentinel.write_bytes(b"existing product\n")

            def reject(mode, diagnostic, *, input_elf=original, **changes):
                encode(manifest_path, {**manifest, **changes})
                patch(mode, sentinel, input_elf=input_elf, error=diagnostic)
                if sentinel.read_bytes() != b"existing product\n":
                    raise RuntimeError(f"{name}: failed link published an output")

            if profile == Profile(profile.abi, profile.little):
                # The complete file includes bytes beyond the section table.
                longer_input = build / "extra-byte.elf"
                longer_input.write_bytes(original.read_bytes() + bytes(1))
                for mode in MODES:
                    reject(mode, "do not reproduce", input_elf=longer_input)
            reject("inplace", "does not fit", replacement="grown.o")
            entry_error = "program entry is outside file-backed executable load segments"
            write(build / "readonly-entry.ld",
                  split.replace("startup PT_LOAD FLAGS(5)", "startup PT_LOAD FLAGS(4)"))
            write(build / "noload-entry.ld", split.replace(".text :", ".text (NOLOAD) :"))
            for script in ("readonly-entry.ld", "noload-entry.ld"):
                reject("section", entry_error, sectionLayout=script)
            if profile.shrinking:
                continue

            # The manifest path must still apply the ELF loader's ISA admission.
            invalid_isa = bytearray(original.read_bytes())
            offset = 48 if profile.abi == "n64" else 36
            order = "little" if profile.little else "big"
            flags = int.from_bytes(invalid_isa[offset:offset + 4], order)
            invalid_isa[offset:offset + 4] = (flags | 0x00010000).to_bytes(4, order)  # EF_MIPS_MACH
            invalid_input = build / "vendor-isa.elf"
            invalid_input.write_bytes(invalid_isa)
            for mode in MODES:
                reject(mode, "vendor/ASE profile is not supported", input_elf=invalid_input)

            # Check an unusable input as well as the candidate section layout.
            bad_input = build / "readonly-entry.elf"
            run([args.lld, "-static", "-T", build / "readonly-entry.ld", "-o", bad_input,
                 *(build / obj for obj in objects)])
            for mode in MODES:
                reject(mode, entry_error, input_elf=bad_input, layout="readonly-entry.ld")

            # Deliver the named-input, same-path results to the guest runner.
            qualify_named_inputs(args, build, out, profile, results[name])

            reject("section", "do not reproduce", objects=["start.o", "updated.o"],
                   original="updated.o")
            reject("section", "missing defined global function", function="absent")
            reject("section", "separate section", sectionLayout="base.ld")
            reject("section", "separate section", section=".wrong")
            reject("section", "changed the program entry", sectionLayout="wrong-entry.ld")
            reject("inplace", "missing defined global function", replacement="start.o")
            reject("inplace", "exactly one entry", original="absent.o")
            opposite = replace(profile, little=not profile.little)
            compile_arithmetic_object(args, build, opposite, "wrong-endian.o", calculator(profile, True))
            reject("section", "ELF linker exited", replacement="wrong-endian.o")
            compile_arithmetic_object(args, build, profile, "adjacent.o", CALC.replace("ADJUST", "7").replace("12345", "9"))
            reject("inplace", "other loaded bytes", replacement="adjacent.o")
            encode(manifest_path, manifest)
            run([args.neverd, "patch", original, *options, "--from-object=updated.o", "-o", sentinel],
                error="cannot be combined")
        check_mixed_float_abis(args, Path(temp), root)
    encode(root / "products.json", {"version": version, "profiles": results, "objects": object_hashes})
    if live_programs:
        encode(root / "live-programs.json", live_programs)
    print(f"Relinked {len(results)} profiles in both modes")


def verify_elf_profile(image, profile, file_type):
    # This runs on the execution host. Native producers only need Python's stdlib.
    abi = profile.abi
    flags = image["e_flags"]
    if profile.historical_isa:
        arch = profile.historical_isa - 1
        level, revision = profile.historical_isa, 0
    else:
        arch = {1: 5, 2: 7, 3: 7, 5: 7, 6: 9}[profile.release] + (profile.release_isa_bits == 64)
        level, revision = profile.release_isa_bits, profile.release
    extension = {"classic": 0, "micromips": 0x02000000, "mips16": 0x04000000}[profile.isa]
    if (image["e_type"] != file_type or image["e_machine"] != "EM_MIPS"
            or image.little_endian != profile.little or image.elfclass != (64 if abi == "n64" else 32)
            or flags >> 28 != arch or flags & 0x06000000 != extension
            or bool(flags & 0x20) != (abi == "n32")
            or flags & 0xf000 != (0x1000 if abi == "o32" else 0)):
        raise ValueError(f"{profile.name}: unexpected ELF header or ABI flags {flags:#x}")
    abi_record = image.get_section_by_name(".MIPS.abiflags")
    data = abi_record.data() if abi_record is not None else b""
    if len(data) < 24:
        raise ValueError(f"{profile.name}: missing or incomplete .MIPS.abiflags record")
    if data[2:4] != bytes((level, revision)):
        raise ValueError(f"{profile.name}: expected ISA level {level}, revision {revision} in .MIPS.abiflags")
    if profile.o32_fp_abi:
        flags1 = int.from_bytes(data[16:20], "little" if image.little_endian else "big")
        expected = {"fpxx": (1, 5, 0), "fp64": (2, 6, 1), "fp64a": (2, 7, 0)}[profile.o32_fp_abi]
        if (data[5], data[7], flags1 & 1) != expected:
            raise ValueError(f"{profile.name}: unexpected CPR1 width, GNU FP ABI or ODDSPREG flag")
        if file_type == "ET_EXEC":
            # Linux reads the FP ABI from the program header at exec time.
            segments = [s for s in image.iter_segments() if s["p_type"] == "PT_MIPS_ABIFLAGS"]
            if (len(segments) != 1 or segments[0]["p_offset"] != abi_record["sh_offset"]
                    or segments[0]["p_filesz"] < 24):
                raise ValueError(f"{profile.name}: program header does not identify the o32 FP ABI record")
    if abi == "o32" and (profile.historical_isa >= 3 or profile.gp64_o32):
        if not flags & 0x100 or data[4] != 2:
            raise ValueError(f"{profile.name}: expected the fork's wide-GPR o32 ELF flags")


def verify_linux_load_pages(image, path):
    # Separate loads must also be disjoint with a 64 KiB MIPS kernel page.
    page_size = 64 * 1024
    previous_end = 0
    for segment in image.iter_segments():
        if segment["p_type"] != "PT_LOAD":
            continue
        start = segment["p_vaddr"]
        end = start + segment["p_memsz"]
        first_page = start // page_size
        end_page = (end + page_size - 1) // page_size
        if end_page == first_page:
            continue
        if end > 1 << image.elfclass:
            raise ValueError(f"{path}: PT_LOAD at {start:#x} exceeds the ELF address width")
        if segment["p_filesz"] or start % page_size:
            if (start - segment["p_offset"]) % page_size:
                raise ValueError(f"{path}: PT_LOAD at {start:#x} has an incongruent offset for a 64 KiB page")
        if first_page < previous_end:
            raise ValueError(f"{path}: PT_LOAD at {start:#x} overlaps a previous 64 KiB load page")
        previous_end = end_page


def checked_mips_symbol(image, symtab, name, expected_isa):
    (index, symbol), = ((i, s) for i, s in enumerate(symtab.iter_symbols()) if s.name == name)
    # MIPS16 uses the whole high nibble. Other functions can carry STO_MIPS_PIC
    # alongside their encoding, for example after a relocatable link.
    other_offset = 5 if image.elfclass == 64 else 13
    table = symtab.data()
    other = table[index * symtab["sh_entsize"] + other_offset]
    if other & 0xf0 == 0xf0:
        isa = "mips16"
    elif other & 0x80:
        isa = "micromips"
    else:
        isa = "classic"
    if isa != expected_isa:
        raise ValueError(f"{name} has ISA marker {other:#x}, expected {expected_isa}")
    return symbol, other


def inspect_elf(image, profile, *, file_type="ET_EXEC", require_pic_marker=False,
                version=PRODUCT_VERSION, calc_isa=None):
    verify_elf_profile(image, profile, file_type)
    if bool(image["e_entry"] & 1) != profile.compressed_entry:
        raise ValueError(f"{profile.name}: incorrect program entry ISA at {image['e_entry']:#x}")

    symtab = image.get_section_by_name(".symtab")
    expected_isa = profile.isa if calc_isa is None else calc_isa
    symbol, other = checked_mips_symbol(image, symtab, "calc", expected_isa)
    if require_pic_marker and not other & 0x20:
        raise ValueError(f"{profile.name}: missing STO_MIPS_PIC on the partially linked calc")
    section = image.get_section(symbol["st_shndx"])
    va, size = symbol["st_value"], symbol["st_size"]
    if profile.entry_alias:
        alias, alias_other = checked_mips_symbol(image, symtab, "_start", expected_isa)
        if (alias["st_info"]["bind"] != "STB_GLOBAL" or alias["st_info"]["type"] != "STT_FUNC"
                or any(alias[key] != symbol[key] for key in ("st_value", "st_size", "st_shndx"))
                or alias_other != other
                or image["e_entry"] & ~1 != va):
            raise ValueError(f"{profile.name}: ELF entry and _start must both designate calc")
    if (symbol["st_info"]["type"] != "STT_FUNC" or not section["sh_flags"] & 4 or size <= 0
            or not section["sh_addr"] <= va <= section["sh_addr"] + section["sh_size"] - size
            or (profile.high_address and va < 1 << 32)):
        raise ValueError(f"{profile.name}: invalid calc range {va:#x}+{size:#x} in {section.name}")
    if profile.linkage or profile.c_pic:
        inspect_linkage(image, profile, symbol, section, aligned_tbss=version >= 25)
    return dict(va=va, offset=section["sh_offset"] + va - section["sh_addr"], size=size, section=section.name)


def verify_dwarf(image, version, placement, line):
    from elftools.dwarf.descriptions import describe_form_class

    dwarf = image.get_dwarf_info()
    unit, = dwarf.iter_CUs()
    if unit["version"] != version or unit["address_size"] != image.elfclass // 8:
        raise ValueError("Unexpected MIPS DWARF version or address size")
    subprogram, = (die for die in unit.iter_DIEs() if die.tag == "DW_TAG_subprogram")
    attrs = subprogram.attributes
    start = attrs["DW_AT_low_pc"].value
    high = attrs["DW_AT_high_pc"]
    end = high.value + (start if describe_form_class(high.form) == "constant" else 0)
    if (attrs["DW_AT_name"].value != b"calc" or attrs["DW_AT_decl_line"].value != line
            or (start, end) != (placement["va"], placement["va"] + placement["size"])):
        raise ValueError(f"DWARF subprogram does not match calc at {placement['va']:#x}")
    program = dwarf.line_program_for_CU(unit)
    states = [e.state for e in program.get_entries() if e.state is not None]
    if (len(states) < 2 or states[0].address != start or not states[-1].end_sequence
            or states[-1].address != end):
        raise ValueError("DWARF line table does not span calc")
    for state in states[:-1]:
        # DWARF 5 numbers files from zero. Earlier line tables start at one.
        index = state.file if version == 5 else state.file - 1
        if (state.end_sequence or state.line != line or not start <= state.address < end
                or not 0 <= index < len(program.header.file_entry)
                or program.header.file_entry[index].name != b"calc.c"):
            raise ValueError(f"DWARF line table does not identify calc.c line {line}")


def execute_image(path, image, profile, expected):
    needs_fpu = profile.release < 6 and profile.linkage and not profile.soft_float
    if profile.fp_select:
        from mips_elf_runtime import run_freestanding_image
        wide = profile.release_isa_bits == 64
        run_freestanding_image(image, profile.release, profile.exit_nr, expected,
                               wide=wide, instruction_limit=4096)
        if profile.o32_fp_abi == "fpxx":
            run_freestanding_image(image, profile.release, profile.exit_nr, expected,
                                   wide=wide, instruction_limit=4096, fpxx_fr1=True)
        # Linux-user qemu-mips accepts o32 but models a 32-bit CPU.
        if profile.gp64_o32:
            return
        # Distribution QEMU provides a microMIPS FPU model for o32 Release 6.
        if profile.isa == "micromips" and (profile.abi != "o32" or profile.release < 6):
            return
    elif profile.isa == "micromips" and (profile.abi != "o32" or profile.gp64_o32 or needs_fpu):
        from mips_elf_runtime import run_freestanding_image
        pointers = None
        if profile.tls_blocks:
            blocks, = image.get_section_by_name(".symtab").get_symbol_by_name("tls_blocks")
            first = blocks["st_value"] + 0x7000
            pointers = (first, first + 768) * 2
        run_freestanding_image(image, profile.release, profile.exit_nr, expected, wide=True,
                               instruction_limit=2048 if profile.linkage else 256,
                               set_thread_area=SET_THREAD_AREA[profile.abi] if profile.tls_model else None,
                               thread_pointers=pointers)
        return
    cpu = None
    if profile.linkage == "dsp":
        cpu = "74Kf" if profile.abi == "o32" else "mips64dspr2"
    elif profile.linkage == "msa":
        cpu = "P5600" if profile.abi == "o32" else "Loongson-3A4000"
    elif profile.release == 6:
        cpu = "mips32r6-generic" if profile.abi == "o32" else "I6400"
    elif profile.isa == "micromips":
        cpu = "M14Kc"
    elif profile.isa == "mips16":
        # The R1 integer fixture can run on a MIPS16 R1 core without an FPU.
        cpu = "4KEmR1" if profile.release == 1 and profile.shrinking else "74Kf"
    path.chmod(0o755)
    if profile.linkage == "entry-stack":
        from mips_elf_runtime import run_entry_stack
        return run_entry_stack(profile.qemu, path, expected, run)
    run([profile.qemu, *(["-cpu", cpu] if cpu else []), path], expected=expected)


def verify_partial_object(path, profile):
    from elftools.elf.elffile import ELFFile

    with path.open("rb") as stream:
        image = ELFFile(stream)
        verify_elf_profile(image, profile, "ET_REL")
        symbols = image.get_section_by_name(".symtab")
        if symbols is None:
            raise ValueError(f"{path}: missing combined object symbol table")
        for name, section in (("_start", ".text.start"), ("calc", ".text.calc")):
            found = symbols.get_symbol_by_name(name) or []
            if (len(found) != 1 or found[0]["st_info"]["type"] != "STT_FUNC"
                    or found[0]["st_info"]["bind"] != "STB_GLOBAL" or found[0]["st_size"] == 0
                    or found[0]["st_shndx"] != image.get_section_index(section)):
                raise ValueError(f"{path}: expected a definition of {name} in {section}")
        relocs = image.get_section_by_name(".rel.text.start" if profile.abi == "o32" else ".rela.text.start")
        if relocs is None or relocs["sh_info"] != image.get_section_index(".text.start"):
            raise ValueError(f"{path}: missing startup relocations")
        targets = image.get_section(relocs["sh_link"])
        startup = image.get_section(relocs["sh_info"]).data()
        order = "little" if image.little_endian else "big"
        calls = {}
        for reloc in relocs.iter_relocations():
            offset = reloc["r_offset"]
            instruction = int.from_bytes(startup[offset:offset + 4], order)
            operations = (reloc["r_info_type"], reloc.entry.get("r_info_type2", 0),
                          reloc.entry.get("r_info_type3", 0))
            calls[offset] = (operations, targets.get_symbol(reloc["r_info_sym"]).name,
                             reloc.entry.get("r_addend", 0), instruction)
        # Each startup call is a JAL to calc with R_MIPS_26 and a zero addend.
        if (relocs.num_relocations() != 3 or len(calls) != 3
                or set(calls.values()) != {((4, 0, 0), "calc", 0, 0x0c000000)}):
            raise ValueError(f"{path}: unexpected startup relocations {calls}")
        for name in ("group_choice", "group_increment"):
            found = symbols.get_symbol_by_name(name) or []
            if (len(found) != 1 or found[0]["st_info"]["bind"] != "STB_WEAK"
                    or not isinstance(found[0]["st_shndx"], int)):
                raise ValueError(f"{path}: expected one defined weak {name}")
        groups = [section for section in image.iter_sections() if section["sh_type"] == "SHT_GROUP"]
        if len(groups) != 1:
            raise ValueError(f"{path}: expected one group for group_increment")
        group = groups[0]
        signature = image.get_section(group["sh_link"]).get_symbol(group["sh_info"])
        data = group.data()
        words = [int.from_bytes(data[i:i + 4], order) for i in range(0, len(data), 4)]
        if signature.name != "group_increment" or words[:1] != [1] or signature["st_shndx"] not in words[1:]:
            raise ValueError(f"{path}: incomplete group_increment COMDAT group")
    return digest(path)


def execute(args):
    from elftools.elf.elffile import ELFFile

    root = args.root.resolve()
    manifest = json.loads((root / "products.json").read_text())
    if "version" in manifest:
        version = manifest["version"]
        if version not in range(2, PRODUCT_VERSION + 1):
            raise ValueError("Unknown MIPS relink products version")
        hashes = manifest["profiles"]
    else:
        # Archived original-format manifests contain the six classic R2 cases.
        version = 1
        hashes = manifest
    suite = manifest.get("suite")
    repeated_upgrade = suite == "second-update-upgrade"
    if repeated_upgrade:
        cases = list(profiles(1))
    elif suite in C_CALL_UPGRADES.values():
        cases = c_call_upgrade_profiles(suite, version)
    else:
        cases = list(profiles(version))
    if set(hashes) != {p.name for p in cases}:
        raise ValueError("MIPS relink products do not match the expected profile set")
    if args.partial_link:
        partial = {}
        for profile in cases:
            folder = root / profile.name
            objects = {name: verify_partial_object(folder / name, profile) for name in ("calc.o", "updated.o")}
            if objects["calc.o"] == objects["updated.o"]:
                raise ValueError(f"{profile.name}: expected distinct original and updated objects")
            partial[profile.name] = objects
        encode(root / "partial-inputs.json", partial)
    if version >= 4:
        object_hashes = manifest["objects"]
        if set(object_hashes) != {p.name for p in cases if p.linkage or p.c_pic or p.o32_fp_abi}:
            raise ValueError("MIPS relink object receipts do not match the expected linkage profiles")
    results, placements, stack_runs = {}, {}, {}
    for profile in cases:
        row, ranges = {}, {}
        original, updated = (81, 29) if profile.shrinking else (25, 37)
        if profile.fp_select:
            original, updated = 41, 73
        elif profile.c_call:
            original, updated = 43, 89
        elif profile.linkage:
            original, updated = 41, 73
        if profile.o32_fp_abi:
            inputs = object_hashes[profile.name]
            expected_inputs = FP_UPGRADE_INPUTS if suite == "o32-fp-compare-upgrade" else FP_INPUTS
            if set(inputs) != {*expected_inputs, "updated.o"}:
                raise ValueError(f"{profile.name}: unexpected floating-point object set")
            for obj, expected_hash in inputs.items():
                path = root / profile.name / obj
                if digest(path) != expected_hash:
                    raise ValueError(f"{path}: SHA-256 mismatch")
                target = replace(profile, isa="classic") if obj in ("caller.o", "start.o") else profile
                with path.open("rb") as stream:
                    verify_elf_profile(ELFFile(stream), target, "ET_REL")
        elif profile.linkage or profile.c_pic:
            verify_linkage_objects(root / profile.name, profile, object_hashes[profile.name], digest)
        expected_results = {"original": original, "section": updated, "inplace": updated}
        if version >= 3 and not (repeated_upgrade or profile.c_call or profile.linkage
                                 or profile.dwarf_version or profile.entry_alias):
            # The larger body returns 61, 56 and 44 for the three startup calls.
            expected_results["section-grown"] = 161
        second_updates = version >= 10 and profile == Profile(profile.abi, profile.little)
        if second_updates:
            expected_results.update(SECOND_UPDATE_EXITS)
        if hashes[profile.name].keys() != expected_results.keys():
            raise ValueError(f"{profile.name}: unexpected set of relink products")
        for case, expected in expected_results.items():
            path = root / profile.name / f"{case}.elf"
            if digest(path) != hashes[profile.name][case]:
                raise ValueError(f"{path}: SHA-256 mismatch")
            with path.open("rb") as source:
                image = ELFFile(source)
                if version >= 25:
                    verify_linux_load_pages(image, path)
                ranges[case] = inspect_elf(image, profile, require_pic_marker=args.partial_link == "pic",
                                           version=version)
                if profile.dwarf_version:
                    verify_dwarf(image, profile.dwarf_version, ranges[case], 14 if case == "original" else 29)
                inputs = execute_image(path, image, profile, expected)
                if inputs is not None:
                    stack_runs.setdefault(profile.name, {})[case] = inputs
            row[case] = expected
        old, inplace = ranges["original"], ranges["inplace"]
        sizes = ranges["section"]["size"], inplace["size"]
        sizes_match = (max(sizes) < old["size"] if profile.shrinking
                       else sizes == (old["size"], old["size"]))
        if suite == "c-call-upgrade-saved" and profile.isa == "mips16":
            sizes_match = sizes[0] == sizes[1] < old["size"]
            unused = old["size"] - inplace["size"]
            if sizes_match:
                nop = (0x6500).to_bytes(2, "little" if profile.little else "big")
                with (root / profile.name / "inplace.elf").open("rb") as source:
                    source.seek(inplace["offset"] + inplace["size"])
                    if source.read(unused) != nop * (unused // 2):
                        raise ValueError(f"{profile.name}: incorrect MIPS16 padding after the new function")
        elif (suite == "c-call-upgrade-pic" and profile.isa != "classic") or suite == "o32-fp-compare-upgrade":
            sizes_match = sizes[0] == sizes[1] <= old["size"]
            if sizes_match and sizes[1] < old["size"]:
                unused = old["size"] - sizes[1]
                with (root / profile.name / "inplace.elf").open("rb") as source:
                    source.seek(inplace["offset"] + sizes[1])
                    if source.read(unused) != bytes(unused):
                        raise ValueError(f"{profile.name}: incorrect extent or contents of the callee slot")
        if (inplace["va"] != old["va"] or inplace["offset"] != old["offset"]
                or not sizes_match):
            raise ValueError(f"{profile.name}: incorrect function placement {ranges}")
        for case in (case for case in ranges if case.startswith("section")):
            section = ranges[case]
            if (section["section"] != ".calc.update"
                    or not (section["va"] >= old["va"] + old["size"]
                            or old["va"] >= section["va"] + section["size"])
                    or (case == "section-grown" and section["size"] <= old["size"])):
                raise ValueError(f"{profile.name}: incorrect {case} placement {section} for {old}")
        if second_updates:
            for first in MODES:
                moved = old if first == "section" else ranges["section"]
                if ranges[f"after-{first}-inplace"] != ranges[first] or ranges[f"after-{first}-section"] != moved:
                    raise ValueError(f"{profile.name}: incorrect second placement after {first}")
        results[profile.name], placements[profile.name] = row, ranges
        if profile.name == "micromips-r2-n64-be":
            from mips_elf_runtime import check_non_executable_entry
            check_non_executable_entry(root / profile.name / "section.elf",
                                       profile.release, profile.exit_nr, updated)
    encode(root / "execution.json", results)
    encode(root / "placements.json", placements)
    if stack_runs:
        encode(root / "entry-stack-execution.json", stack_runs)
    print(f"Executed {sum(map(len, results.values()))} complete ELF files across {len(results)} profiles")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    patch = commands.add_parser("qualify")
    patch.add_argument("--root", required=True, type=Path)
    for tool in ("neverd", "mc", "llc", "lld"):
        patch.add_argument("--" + tool, required=True)
    patch.add_argument("--clang", help="also compile the C aggregate and variadic calls with this fork Clang")
    patch.add_argument("--live-programs", action="store_true",
                       help="run both generations during same-path publication using Linux qemu-user")
    upgrade = commands.add_parser("upgrade")
    upgrade.add_argument("--root", required=True, type=Path)
    upgrade.add_argument("--neverd", required=True)
    upgrade.add_argument("--original-tools", required=True, type=Path)
    upgrade.add_argument("--tools", required=True, type=Path)
    upgrade.add_argument("--second-updates", action="store_true",
                         help="update both first-generation ELF placements with the later fork")
    upgrade.add_argument("--c-calls", nargs="?", const="direct", choices=C_CALL_UPGRADES,
                         help="relink previous C inputs for calls, PIC, o32 comparisons, or floating-point selects")
    upgrade.add_argument("--archive-tool", type=Path,
                         help="use fork llvm-ar to check lazy member selection during a partial link")
    runtime = commands.add_parser("execute")
    runtime.add_argument("--root", required=True, type=Path)
    for command in (upgrade, runtime):
        command.add_argument("--partial-link", nargs="?", const="static", choices=("static", "pic"),
                             help="combine the startup and weak definitions with a static or PIC callee")
    args = parser.parse_args()
    if args.command == "upgrade" and args.archive_tool and not args.partial_link:
        parser.error("--archive-tool requires --partial-link")
    if args.command == "upgrade" and args.c_calls and args.partial_link:
        parser.error("--c-calls and --partial-link select different input sets")
    if args.command == "upgrade" and args.second_updates and (args.c_calls or args.partial_link):
        parser.error("--second-updates uses the six scalar arithmetic profiles")
    {"qualify": qualify, "upgrade": qualify_upgrade, "execute": execute}[args.command](args)
