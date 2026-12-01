#!/usr/bin/env python3
"""Relink and execute source-built MIPS programs with DWARF frame walks and exception cleanups."""

import argparse
from dataclasses import replace
from itertools import groupby
import json
import os
from pathlib import Path
import shutil
import stat
import tempfile

from check_mips_elf_relink import ABIS, FIXTURES, MODES, Profile, c_target_flags, digest, encode, execute_image, run, verify_elf_profile
from mips_relink_cxx import build_typed_group, execute_typed_cxx, typed_profiles

SOURCES = FIXTURES / "unwind"
EXITS = {"original": 41, "section": 73, "inplace": 73, "larger-section": 89,
         "direct-larger-inplace": 89, "missing-frame": 170}
CLEANUP_EXITS = {"original": 41, "section": 73, "inplace": 73, "no-cleanup": 184}


def runtime_profiles(include_r6):
    for abi in ABIS:
        for little in (False, True):
            for release in ((2, 6) if include_r6 else (2,)):
                profile = Profile(abi, little, release=release)
                group = profile.name + ("-r6" if release == 6 else "")
                encodings = ("classic", "micromips")
                if abi == "o32" and release == 2:
                    encodings += ("mips16",)
                yield profile, group, encodings


def compile_runtime(args, profile, build):
    runtime = args.llvm / "libunwind"
    sysroot = args.headers / profile.linux_sysroot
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


def compile_cleanup_runtime(args, build, runtime, flags):
    unwind = args.llvm / "libunwind/src"
    builtins = args.llvm / "compiler-rt/lib/builtins"
    personality = builtins / "gcc_personality_v0.c"
    # The cleanup driver supplies the same entry point as the frame-walk driver.
    objects = [obj for obj in runtime if obj.name != "driver.o"]
    # compiler-rt passes __FILE__ to its abort helper. The loaded string must
    # agree for objects built under different host checkout paths.
    sources = [(unwind / "UnwindLevel1.c", []), (unwind / "UnwindLevel1-gcc-ext.c", []),
               (personality, [f"-fmacro-prefix-map={personality}={personality.name}"]),
               (builtins / "int_util.c", []),
               (SOURCES / "cleanup_driver.c", ["-fexceptions"])]
    for source, options in sources:
        obj = build / (source.stem + ".o")
        run([args.clang, *flags, *options, "-c", source, "-o", obj])
        objects.append(obj)
    return objects


def link_profile(args, profile, build, out, runtime, flags, *, cleanup=False):
    if profile.isa != "classic":
        flags = [*flags, "-mips16" if profile.isa == "mips16" else "-mmicromips", "-mlong-calls"]
    if cleanup:
        for name, bias in (("calc", 29), ("updated", 61), ("no-cleanup", 61)):
            exceptions = "-fno-exceptions" if name == "no-cleanup" else "-fexceptions"
            run([args.clang, *flags, exceptions, f"-DBIAS={bias}", "-c", SOURCES / "cleanup.c",
                 "-o", build / (name + ".o")])
    else:
        for name, frames, bias in (("calc", 8, 34), ("updated", 8, 66), ("larger", 16, 82), ("missing", 8, 66)):
            no_table = ["-fno-unwind-tables", "-fno-asynchronous-unwind-tables"] if name == "missing" else []
            run([args.clang, *flags, *no_table, f"-DFRAME_WORDS={frames}", f"-DBIAS={bias}",
                 "-c", SOURCES / "calc.c", "-o", build / (name + ".o")])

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

    if cleanup:
        link("inplace", "no-cleanup.o", out / "no-cleanup.elf")
        return {name: digest(out / (name + ".elf")) for name in CLEANUP_EXITS}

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
    products, cleanups = {}, {}
    with tempfile.TemporaryDirectory(prefix="mips unwind ") as root:
        for classic, group, encodings in runtime_profiles(args.with_cleanups):
            shared = Path(root) / group
            shared.mkdir()
            runtime, flags = compile_runtime(args, classic, shared)
            if args.with_cleanups:
                cleanup_runtime = compile_cleanup_runtime(args, shared, runtime, flags)
            for isa in encodings:
                profile = replace(classic, isa=isa)
                name = f"{isa}-{group}"
                build, output = shared / isa, args.root / name
                build.mkdir()
                output.mkdir(parents=True, exist_ok=True)
                products[name] = link_profile(args, profile, build, output, runtime, flags)
                if args.with_cleanups:
                    cleanup_build, cleanup_output = build / "cleanup", args.root / "cleanup" / name
                    cleanup_build.mkdir()
                    cleanup_output.mkdir(parents=True, exist_ok=True)
                    cleanups[name] = link_profile(args, profile, cleanup_build, cleanup_output,
                                                  cleanup_runtime, flags, cleanup=True)
    encode(args.root / "unwind-products.json", products)
    if args.with_cleanups:
        encode(args.root / "cleanup/unwind-products.json", cleanups)


def inspect_frame(image, profile, case, *, cleanup):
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
    if cleanup:
        table = image.get_section_by_name(".gcc_except_table")
        if not table or not any(s["p_type"] == "PT_LOAD" and s.section_in_segment(table) for s in image.iter_segments()):
            raise ValueError(f"{profile.name}: missing loaded .gcc_except_table")
        lsda = frames[0].lsda_pointer
        if case == "no-cleanup":
            if lsda is not None:
                raise ValueError(f"{profile.name}: disabled cleanup still has an LSDA")
        elif lsda is None or not table["sh_addr"] <= lsda < table["sh_addr"] + table["sh_size"]:
            raise ValueError(f"{profile.name}/{case}: frame does not reference the loaded exception table")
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


def execute_suite(root, *, include_r6, cleanup=False):
    from elftools.elf.elffile import ELFFile
    from mips_elf_runtime import run_freestanding_image

    exits = CLEANUP_EXITS if cleanup else EXITS
    manifests = json.loads((root / "unwind-products.json").read_text())
    results = {}
    for classic, group, encodings in runtime_profiles(include_r6):
        for isa in encodings:
            profile = replace(classic, isa=isa)
            name = f"{isa}-{group}"
            row, functions = {}, {}
            for case, expected in exits.items():
                path = root / name / (case + ".elf")
                if digest(path) != manifests[name][case]:
                    raise ValueError(f"{name}/{case}: file digest changed")
                with path.open("rb") as stream:
                    image = ELFFile(stream)
                    functions[case] = inspect_frame(image, profile, case, cleanup=cleanup)
                    if isa == "micromips":
                        run_freestanding_image(image, profile.release, profile.exit_nr, expected, wide=True,
                                               instruction_limit=4000000 if cleanup else 1500000)
                    else:
                        execute_image(path, image, profile, expected)
                row[case] = expected
            original = functions["original"]
            for case in (("section",) if cleanup else ("section", "larger-section")):
                if functions[case][1] != ".calc.update" or functions[case][0] == original[0]:
                    raise ValueError(f"{name}/{case}: misplaced function")
            if functions["inplace"][:2] != original[:2]:
                raise ValueError(f"{name}: in-place replacement moved")
            if not cleanup:
                if (functions["missing-frame"] != functions["inplace"]
                        or len(functions["direct-larger-inplace"][2]) != len(original[2])):
                    raise ValueError(f"{name}: unexpected code in frame controls")
                directory = root / name
                check_loaded_difference(directory / "original.elf", directory / "direct-larger-inplace.elf",
                                        original[0], len(original[2]))
            results[name] = row
    if set(results) != set(manifests) or any(set(row) != exits.keys() for row in manifests.values()):
        raise ValueError("Unexpected unwind profile or executable in the manifest")
    encode(root / "unwind-execution.json", results)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    build = commands.add_parser("build")
    execute = commands.add_parser("execute")
    upgrade = commands.add_parser("upgrade-cxx", help="relink earlier C++ programs in each instruction mode")
    check_upgrade = commands.add_parser("execute-cxx-upgrade", help="run the cross-release C++ programs")
    check_upgrade.add_argument("--original-clang-version", type=Path,
                               help="require the original ELFs to contain only this Clang producer (--version output)")
    for command in (build, execute, upgrade, check_upgrade):
        command.add_argument("--root", required=True, type=Path)
        command.add_argument("--second-updates", action="store_true",
                             help="check consecutive section and inplace C++ updates for every selected instruction mode")
    for command in (build, upgrade):
        command.add_argument("--llvm", required=True, type=Path, help="current LLVM headers and libunwind source tree")
        command.add_argument("--headers", required=True, type=Path, help="target Linux sysroots")
        for tool in ("clang", "lld", "neverd"):
            command.add_argument("--" + tool, required=True, type=Path)
    upgrade.add_argument("--original-clang", required=True, type=Path)
    upgrade.add_argument("--original-lld", required=True, type=Path)
    upgrade.add_argument("--original-llvm", required=True, type=Path, help="original LLVM headers and libunwind source tree")
    upgrade.add_argument("--original-fixture", choices=("scalar", "rethrow", "class"), default="scalar",
                         help="reproduce the original C++ program and its n64 link address")
    upgrade.add_argument("--keep-compressed-inputs", action="store_true",
                         help="keep the original compressed ELF, runtime and exception tables when the releases are compatible")
    for command in (build, execute):
        command.add_argument("--with-cxx", nargs="?", const="mips16", choices=("mips16", "all-abis", "all-encodings"),
                             help="exercise typed exceptions with the static GNU C++ runtime (MIPS16 o32 LE, all R2/R6 ABIs, or every instruction mode)")
        command.add_argument("--with-cleanups", action="store_true",
                             help="include Release 6 frame walks and run exception cleanups for all profiles")
    args = parser.parse_args()
    if args.action in ("build", "execute") and args.second_updates and not args.with_cxx:
        parser.error(f"{args.action} --second-updates requires --with-cxx")
    if args.action in ("build", "upgrade-cxx"):
        # The relink CLI runs LLD in the manifest's input directory.
        # Keep the ld.lld driver name when the executable is a symlink to lld.
        args.lld = args.lld.absolute()
    if args.action == "upgrade-cxx":
        previous = (args.original_clang, args.original_lld.absolute(), args.original_llvm)
        for target, profiles in groupby(typed_profiles("all-encodings"), key=lambda case: case[0].linux_sysroot):
            cases = list(profiles)
            sdk = args.headers / target / "cxx"
            if args.keep_compressed_inputs:
                build_typed_group(args, cases, sdk, original_tools=previous, original_fixture=args.original_fixture,
                                  second_updates=args.second_updates)
                continue
            build_typed_group(args, [case for case in cases if case[0].isa == "classic"], sdk,
                              original_tools=previous, original_fixture=args.original_fixture,
                              second_updates=args.second_updates)
            # r19 compressed code needs the current exception tables and unwinder.
            # Preserve the original caller across the baseline rebuild and both updates.
            build_typed_group(args, [case for case in cases if case[0].isa != "classic"], sdk,
                              caller_tools=(args.original_clang, args.original_llvm), original_fixture=args.original_fixture,
                              second_updates=args.second_updates)
        return
    if args.action == "execute-cxx-upgrade":
        producer = None
        if args.original_clang_version:
            lines = args.original_clang_version.read_bytes().splitlines()
            if not lines or not lines[0].startswith(b"clang version "):
                raise ValueError("Expected the original Clang --version output")
            producer = lines[0]
        for profile, output in typed_profiles("all-encodings"):
            execute_typed_cxx(args.root / output, profile, all_encodings=True, original_producer=producer,
                              second_updates=args.second_updates)
        return
    if args.action == "build":
        build_all(args)
        if args.with_cxx:
            for target, profiles in groupby(typed_profiles(args.with_cxx), key=lambda case: case[0].linux_sysroot):
                sdk = args.headers / target / "cxx"
                if args.with_cxx == "mips16" and not sdk.is_dir():
                    sdk = args.headers / "mipsel-cxx"  # Original o32-only header bundles.
                build_typed_group(args, list(profiles), sdk, second_updates=args.second_updates)
    else:
        execute_suite(args.root, include_r6=args.with_cleanups)
        if args.with_cleanups:
            execute_suite(args.root / "cleanup", include_r6=True, cleanup=True)
        if args.with_cxx:
            for profile, output in typed_profiles(args.with_cxx):
                execute_typed_cxx(args.root / output, profile, all_encodings=args.with_cxx == "all-encodings",
                                  second_updates=args.second_updates)


if __name__ == "__main__":
    main()
