#!/usr/bin/env python3
"""Relink and execute source-built MIPS programs that walk their own DWARF frames."""

import argparse
from dataclasses import replace
import json
import os
from pathlib import Path
import shutil
import stat
import tempfile

from check_mips_elf_relink import ABIS, FIXTURES, MODES, Profile, c_target_flags, digest, encode, run, verify_elf_profile

SOURCES = FIXTURES / "unwind"
EXITS = {"original": 41, "section": 73, "inplace": 73, "larger-section": 89,
         "direct-larger-inplace": 89, "missing-frame": 170}


def encodings(abi):
    return ("classic", "micromips", "mips16") if abi == "o32" else ("classic", "micromips")


def compile_runtime(args, profile, build):
    runtime = args.llvm / "libunwind"
    arch, env, _ = ABIS[profile.abi]
    sysroot = args.headers / (arch + ("el" if profile.little else "") + "-linux-" + env)
    flags = [*c_target_flags(profile), "-fno-optimize-sibling-calls", "-funwind-tables",
             "-nostdinc", "-isystem", args.llvm / "clang/lib/Headers", "-isystem", sysroot / "include",
             "-I", runtime / "include", "-D_LIBUNWIND_IS_BAREMETAL", "-D_LIBUNWIND_IS_NATIVE_ONLY",
             "-D_LIBUNWIND_HAS_NO_THREADS", "-D_LIBUNWIND_NO_HEAP", "-DNDEBUG"]
    cxx = ["-std=c++17", "-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics", "-fno-use-cxa-atexit"]
    sources = [("start.o", SOURCES / "start.S", [f"-DEXIT_NR={profile.exit_nr}"]),
               ("driver.o", SOURCES / "driver.c", []), ("memory.o", SOURCES / "memory.c", []),
               ("runtime.o", runtime / "src/libunwind.cpp", cxx),
               ("save.o", runtime / "src/UnwindRegistersSave.S", []),
               ("restore.o", runtime / "src/UnwindRegistersRestore.S", [])]
    for name, source, extra in sources:
        run([args.clang, *flags, *extra, "-c", source, "-o", build / name])
    return [build / name for name, _, _ in sources], flags


def link_profile(args, profile, build, out, runtime, flags):
    source = SOURCES / "calc.c"
    if profile.isa != "classic":
        flags = [*flags, "-mips16" if profile.isa == "mips16" else "-mmicromips", "-mlong-calls"]
    for name, frames, bias in (("calc", 8, 34), ("updated", 8, 66), ("larger", 16, 82), ("missing", 8, 66)):
        no_table = ["-fno-unwind-tables", "-fno-asynchronous-unwind-tables"] if name == "missing" else []
        run([args.clang, *flags, *no_table, f"-DFRAME_WORDS={frames}", f"-DBIAS={bias}",
             "-c", source, "-o", build / (name + ".o")])

    base = 0x120000000 if profile.abi == "n64" else 0x400000
    template = (SOURCES / "layout.ld.in").read_text()
    for mode in MODES:
        section = mode == "section"
        script = (template.replace("IMAGE_BASE", hex(base + (0x100000 if section else 0)))
                  .replace("ORIGINAL_CALC", "" if section else "*(.code_calc)")
                  .replace("UPDATED_SECTION", ".calc.update ALIGN(0x1000) : { *(.code_calc) } :code" if section else ""))
        (build / (mode + ".ld")).write_text(script)
    objects = [os.path.relpath(obj, build) for obj in runtime] + ["calc.o"]
    manifest = dict(objects=objects, original="calc.o", replacement="updated.o", function="calc",
                    layout="inplace.ld", section=".calc.update", sectionLayout="section.ld")
    manifest_path = build / "relink.json"
    encode(manifest_path, manifest)
    original = out / "original.elf"

    def link(mode, obj, destination):
        run([args.lld, "-static", "-T", build / (mode + ".ld"), "-o", destination, *runtime, build / obj])

    def patch(mode, destination, error=None):
        run([args.neverd, "patch", original, f"--relink={manifest_path}", f"--linker-path={args.lld}",
             f"--mode={mode}", "-o", destination], error=error)

    link("inplace", "calc.o", original)
    reference = build / "reference.elf"
    for mode in MODES:
        output = out / (mode + ".elf")
        patch(mode, output)
        link(mode, "updated.o", reference)
        if digest(output) != digest(reference):
            raise ValueError(f"{out.name}: {mode} differs from the direct link")

    encode(manifest_path, {**manifest, "replacement": "larger.o"})
    output = out / "larger-section.elf"
    patch("section", output)
    link("section", "larger.o", reference)
    if digest(output) != digest(reference):
        raise ValueError(f"{out.name}: larger frame differs from the direct section link")
    link("inplace", "larger.o", out / "direct-larger-inplace.elf")
    link("inplace", "missing.o", out / "missing-frame.elf")
    previous = build / "previous.elf"
    shutil.copy2(out / "inplace.elf", previous)
    before = digest(previous), stat.S_IMODE(previous.stat().st_mode)
    patch("inplace", previous, error="inplace relink changed other loaded bytes")
    if (digest(previous), stat.S_IMODE(previous.stat().st_mode)) != before:
        raise ValueError(f"{out.name}: rejected frame change replaced the prior output")
    return {name: digest(out / (name + ".elf")) for name in EXITS}


def build_all(args):
    products = {}
    with tempfile.TemporaryDirectory(prefix="mips unwind ") as root:
        for abi in ABIS:
            for little in (False, True):
                classic = Profile(abi, little)
                shared = Path(root) / classic.name
                shared.mkdir()
                runtime, flags = compile_runtime(args, classic, shared)
                for isa in encodings(abi):
                    profile = replace(classic, isa=isa)
                    name = f"{isa}-{classic.name}"
                    build, output = shared / isa, args.root / name
                    build.mkdir()
                    output.mkdir(parents=True, exist_ok=True)
                    products[name] = link_profile(args, profile, build, output, runtime, flags)
    encode(args.root / "unwind-products.json", products)


def inspect_frame(image, profile, case):
    from elftools.dwarf.callframe import FDE

    verify_elf_profile(image, profile, "ET_EXEC")
    section = image.get_section_by_name(".eh_frame")
    if not section or not any(s["p_type"] == "PT_LOAD" and s.section_in_segment(section) for s in image.iter_segments()):
        raise ValueError(f"{profile.name}: missing loaded .eh_frame")
    calc, = image.get_section_by_name(".symtab").get_symbol_by_name("calc")
    start, size = calc["st_value"] & ~1, calc["st_size"]
    table = image.get_dwarf_info(relocate_dwarf_sections=False).EH_CFI_entries()
    frames = [f for f in table if isinstance(f, FDE) and (f["initial_location"] & ~1) == start]
    if [f["address_range"] for f in frames] != ([] if case == "missing-frame" else [size]):
        raise ValueError(f"{profile.name}: unexpected frame coverage for {case}")
    code = image.get_section(calc["st_shndx"])
    offset = start - code["sh_addr"]
    return start, code.name, code.data()[offset:offset + size]


def check_loaded_difference(original, alternative, address, size):
    from elftools.elf.elffile import ELFFile

    with original.open("rb") as before, alternative.open("rb") as after:
        first, second = ELFFile(before), ELFFile(after)
        frames = first.get_section_by_name(".eh_frame")
        def loads(image):
            return [s for s in image.iter_segments() if s["p_type"] == "PT_LOAD"]

        changed_frame = False
        for left, right in zip(loads(first), loads(second), strict=True):
            if left.header != right.header:
                raise ValueError(f"{alternative}: larger-frame control changed a load segment")
            for offset, (old, new) in enumerate(zip(left.data(), right.data(), strict=True)):
                pc = left["p_vaddr"] + offset
                if old == new or address <= pc < address + size:
                    continue
                if not frames["sh_addr"] <= pc < frames["sh_addr"] + frames["sh_size"]:
                    raise ValueError(f"{alternative}: unrelated loaded byte changed at {pc:#x}")
                changed_frame = True
        if not changed_frame:
            raise ValueError(f"{alternative}: larger frame did not change loaded unwind data")


def execute_all(args):
    from elftools.elf.elffile import ELFFile
    from mips_elf_runtime import run_micromips64

    manifests = json.loads((args.root / "unwind-products.json").read_text())
    results = {}
    for abi in ABIS:
        for little in (False, True):
            classic = Profile(abi, little)
            for isa in encodings(abi):
                profile = replace(classic, isa=isa)
                name = f"{isa}-{classic.name}"
                row, functions = {}, {}
                for case, expected in EXITS.items():
                    path = args.root / name / (case + ".elf")
                    if digest(path) != manifests[name][case]:
                        raise ValueError(f"{name}/{case}: file digest changed")
                    with path.open("rb") as stream:
                        image = ELFFile(stream)
                        functions[case] = inspect_frame(image, profile, case)
                        if isa == "micromips":
                            run_micromips64(image, profile.release, profile.exit_nr, expected, instruction_limit=1500000)
                        else:
                            qemu = {"o32": "mips", "n32": "mipsn32", "n64": "mips64"}[abi]
                            path.chmod(0o755)
                            cpu = ["-cpu", "74Kf"] if isa == "mips16" else []
                            run(["qemu-" + qemu + ("el" if little else ""), *cpu, path], expected=expected)
                    row[case] = expected
                original = functions["original"]
                for case in ("section", "larger-section"):
                    if functions[case][1] != ".calc.update" or functions[case][0] == original[0]:
                        raise ValueError(f"{name}/{case}: misplaced function")
                if (functions["inplace"][:2] != original[:2] or functions["missing-frame"] != functions["inplace"]
                        or len(functions["direct-larger-inplace"][2]) != len(original[2])):
                    raise ValueError(f"{name}: unexpected in-place code or missing-frame control")
                directory = args.root / name
                check_loaded_difference(directory / "original.elf", directory / "direct-larger-inplace.elf",
                                        original[0], len(original[2]))
                results[name] = row
    if set(results) != set(manifests) or any(set(row) != EXITS.keys() for row in manifests.values()):
        raise ValueError("Unexpected unwind profile or executable in the manifest")
    encode(args.root / "unwind-execution.json", results)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    build = commands.add_parser("build")
    build.add_argument("--root", required=True, type=Path)
    build.add_argument("--llvm", required=True, type=Path, help="checkout of the pinned NeverSight LLVM fork")
    build.add_argument("--headers", required=True, type=Path, help="directory containing the six target sysroots")
    for tool in ("clang", "lld", "neverd"):
        build.add_argument("--" + tool, required=True, type=Path)
    execute = commands.add_parser("execute")
    execute.add_argument("--root", required=True, type=Path)
    args = parser.parse_args()
    if args.action == "build":
        # The relink CLI runs LLD in the manifest's input directory.
        # Keep the ld.lld driver name when the executable is a symlink to lld.
        args.lld = args.lld.absolute()
        build_all(args)
    else:
        execute_all(args)


if __name__ == "__main__":
    main()
