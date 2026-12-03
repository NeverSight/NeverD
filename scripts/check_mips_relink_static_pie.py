#!/usr/bin/env python3
"""Relink static MIPS PIEs and check their arithmetic results at the Linux load address."""

import argparse
from functools import partial
import json
from pathlib import Path
import shutil
import stat
import subprocess
import tempfile

from check_mips_elf_relink import (ABIS, FIXTURES, MODES, SECOND_UPDATE_EXITS, STATIC_PIE_LINK_FLAGS as LINK, Profile, calculator,
                                   compile_arithmetic_object, digest, encode, inspect_elf, qualify_second_updates, run,
                                   startup, tools_in, verify_linux_load_pages)


EXITS = {"original": 25, "section": 37, "inplace": 37}


def startup_with_pc(profile):
    # A Release 2 branch-and-link places the address after its delay slot in $ra.
    # Send that PC to the Linux parent before the usual three arithmetic calls.
    wide = profile.abi == "n64"
    size = 8 if wide else 4
    adjust, store = ("daddiu", "sd") if wide else ("addiu", "sw")
    write_nr = {"o32": 4004, "n32": 6001, "n64": 5001}[profile.abi]
    probe = f"""_start:
    bal .Lpc
    nop
.Lpc:
    {adjust} $sp, $sp, -16
    {store} $ra, 0($sp)
    addiu $4, $zero, 1
    move $5, $sp
    addiu $6, $zero, {size}
    addiu $2, $zero, {write_nr}
    syscall
    {adjust} $sp, $sp, 16
"""
    return startup(profile).replace("_start:\n", probe).replace("jal calc", "bal calc")


def build_profile(args, profile, old, new, work, out):
    run([old.mc, "-filetype=obj", f"-triple={profile.triple}", f"-mcpu={profile.cpu}",
         f"-target-abi={profile.abi}", "-o", work / "start.o", "-"], source=startup_with_pc(profile))
    compile_arithmetic_object(old, work, profile, "calc.o", calculator(profile, False), pic=True)
    compile_arithmetic_object(new, work, profile, "updated.o", calculator(profile, True), pic=True)
    startup_input = "start.o"
    if args.archive_tool:
        # ENTRY(_start) extracts start.o. Extracting unused.o as well would
        # introduce its undefined reference and prevent a complete static link.
        compile_arithmetic_object(old, work, profile, "unused.o", (FIXTURES / "archive_unused.ll").read_text(), pic=True)
        startup_input = "startup.a"
        run([args.archive_tool, "--format=gnu", "rcsD", startup_input, "start.o", "unused.o"], cwd=work)
    (work / "base.ld").write_text("ENTRY(_start)\n")
    placement = "AFTER" if args.archive_tool else "BEFORE"
    (work / "section.ld").write_text("ENTRY(_start)\nSECTIONS { .calc.update : { *(.text.calc) } } "
                                     f"INSERT {placement} .text;\n")
    manifest = {"objects": [startup_input, "calc.o"], "original": "calc.o", "replacement": "updated.o",
                "function": "calc", "layout": "base.ld", "sectionLayout": "section.ld",
                "section": ".calc.update", "linuxPageSize": 65536}
    manifest_path = work / "manifest.json"
    encode(manifest_path, manifest)
    original = out / "original.elf"
    run([old.lld, *LINK, "-T", "base.ld", "-o", original, *manifest["objects"]], cwd=work)

    def patch(mode, target, *, input_elf, original_linker=old.lld, error=None):
        run([args.neverd, "patch", input_elf, f"--relink={manifest_path}", f"--mode={mode}",
             f"--original-linker-path={original_linker}", f"--linker-path={new.lld}", "-o", target], error=error)

    direct = work / "direct.elf"
    for mode in MODES:
        layout = "section.ld" if mode == "section" else "base.ld"
        run([new.lld, *LINK, "-T", layout, "-o", direct, startup_input, "updated.o"], cwd=work)
        product = out / (mode + ".elf")
        patch(mode, product, input_elf=original)
        if digest(product) != digest(direct):
            raise ValueError(f"{profile.name}: {mode} static PIE differs from independent LLD output")

    # Exercise both runtime contracts on the same set of PIC objects.
    shared = work / "libowned.so"
    run([old.lld, "-shared", "-soname", shared.name, "-o", shared, "calc.o"], cwd=work)
    interpreter = work / "interpreter.elf"
    run([old.lld, "-pie", "--dynamic-linker=/lib/ld.so.1", "-T", "base.ld", "-o", interpreter,
         *manifest["objects"]], cwd=work)
    for mode in MODES:
        layout = manifest["sectionLayout" if mode == "section" else "layout"]
        run([new.lld, "-pie", "--dynamic-linker=/lib/ld.so.1", "-T", layout, "-o", direct,
             startup_input, "updated.o"], cwd=work)
        product = work / f"interpreted-{mode}.elf"
        patch(mode, product, input_elf=interpreter)
        if digest(product) != digest(direct):
            raise ValueError(f"{profile.name}: {mode} interpreted PIE differs from direct LLD output")
    needed = work / "needed.elf"
    run([old.lld, "-pie", "--no-dynamic-linker", "--no-as-needed", "-T", "base.ld", "-o", needed,
         *manifest["objects"], shared.name], cwd=work)
    def reject(input_elf, error):
        for mode in MODES:
            previous = out / (mode + ".elf")
            saved = digest(previous), stat.S_IMODE(previous.stat().st_mode)
            patch(mode, previous, input_elf=input_elf, error=error)
            if (digest(previous), stat.S_IMODE(previous.stat().st_mode)) != saved:
                raise ValueError(f"{profile.name}: rejected {input_elf.name} changed the previous {mode} output")

    for rejected, error in ((shared, "requires a static PIE"), (needed, "requires no shared libraries"),
                            (out / "inplace.elf", "do not reproduce")):
        reject(rejected, error)
    if args.archive_tool:
        # Keep the extracted ELF objects identical across archive encodings.
        # Both modes must reproduce the same products the Linux job executes.
        member = "startup member with a long name.o"
        shutil.copyfile(work / "start.o", work / member)
        for fmt, flags in (("gnu", "rcSD"), ("bsd", "rcsD"), ("darwin", "rcsD")):
            archive = f"{fmt}.a"
            run([args.archive_tool, f"--format={fmt}", flags, archive, member, "unused.o"], cwd=work)
            encode(manifest_path, {**manifest, "objects": [archive, "calc.o"]})
            for mode in MODES:
                product = work / f"{fmt}-{mode}.elf"
                patch(mode, product, input_elf=original)
                if digest(product) != digest(out / (mode + ".elf")):
                    raise ValueError(f"{profile.name}: {fmt} archive changed the {mode} ELF")
        run([args.archive_tool, "--format=gnu", "rcsDT", "thin.a", "start.o"], cwd=work)
        run([args.archive_tool, "--format=gnu", "rcsD", "replacement.a", "updated.o"], cwd=work)
        for change, message in (({"objects": ["thin.a", "calc.o"]}, "thin archive members"),
                                ({"original": startup_input}, "standalone MIPS relocatable object"),
                                ({"replacement": "replacement.a"}, "standalone MIPS relocatable object")):
            encode(manifest_path, {**manifest, **change})
            reject(original, message)
        encode(manifest_path, manifest)
    results = {name: digest(out / (name + ".elf")) for name in EXITS}
    if args.second_updates:
        # The first update was linked with the new toolchain, even when the
        # original came from an older release.
        results.update(qualify_second_updates(new, work, out, profile, manifest,
                                              partial(patch, original_linker=new.lld), static_pie=True))
    return results


def execute_profile(profile, directory, hashes, *, second_updates=False, static_pie=True):
    from elftools.elf.elffile import ELFFile

    exits = {**EXITS, **SECOND_UPDATE_EXITS} if second_updates else EXITS
    if hashes.keys() != exits.keys():
        raise ValueError(f"Missing relink products for {profile.name}")
    results = {}
    for name, expected in exits.items():
        path = directory / (name + ".elf")
        if digest(path) != hashes[name]:
            raise ValueError(f"{path.name} differs from its native build")
        with path.open("rb") as stream:
            elf = ELFFile(stream)
            location = inspect_elf(elf, profile, file_type="ET_DYN" if static_pie else "ET_EXEC")
            verify_linux_load_pages(elf, path)
            if any(elf.iter_segments(type="PT_INTERP")):
                raise ValueError(f"{path.name} requests an external interpreter")
            if static_pie:
                dynamic, = elf.iter_segments(type="PT_DYNAMIC")
                tags = list(dynamic.iter_tags())
                if (any(t.entry.d_tag == "DT_NEEDED" for t in tags)
                        or not any(t.entry.d_tag == "DT_FLAGS_1" and t.entry.d_val & 0x08000000 for t in tags)):
                    raise ValueError(f"{path.name} is not a self-contained PIE")
            entry = elf.header.e_entry
        size = 8 if profile.abi == "n64" else 4
        cpu = "24Kf" if profile.abi == "o32" else "MIPS64R2-generic"
        # The CI artifact is extracted without the executable permission bits.
        path.chmod(0o755)
        result = subprocess.run([profile.qemu, "-cpu", cpu, path], capture_output=True, timeout=60)
        if result.returncode != expected or len(result.stdout) != size:
            raise ValueError(f"{profile.name}: {name} returned {result.returncode} with PC bytes {result.stdout!r}")
        runtime = int.from_bytes(result.stdout, "little" if profile.little else "big") - 8
        if static_pie and runtime <= entry:
            raise ValueError(f"{profile.name}: {name} did not run at a positive load bias")
        if not static_pie and runtime != entry:
            raise ValueError(f"{profile.name}: {name} did not run at its linked entry")
        results[name] = {"sha256": hashes[name], "exit": expected, "entry": entry,
                         "runtimeEntry": runtime, "function": location}
    original = results["original"]["function"]
    separate = results["section"]["function"]
    if (separate["section"] != ".calc.update" or separate["section"] == original["section"]
            or (original["va"] < separate["va"] + separate["size"] and separate["va"] < original["va"] + original["size"])):
        raise ValueError(f"{profile.name}: section output did not move calc into its own section")
    if results["inplace"]["function"] != original or results["inplace"]["entry"] != results["original"]["entry"]:
        raise ValueError(f"{profile.name}: inplace output moved calc or the entry point")
    if second_updates:
        for first in MODES:
            # Both reference layouts are present above. A second section link
            # moves back to the other layout, including its program entry.
            moved = results["original" if first == "section" else "section"]
            for mode, reference in (("inplace", results[first]), ("section", moved)):
                key = f"after-{first}-{mode}"
                if any(results[key][field] != reference[field] for field in ("function", "entry")):
                    raise ValueError(f"{profile.name}: incorrect placement of calc or entry for {key}")
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="operation", required=True)
    build = commands.add_parser("build")
    execute = commands.add_parser("execute")
    for command in (build, execute):
        command.add_argument("--root", type=Path, required=True)
        command.add_argument("--second-updates", action="store_true",
                             help="require all four mode sequences using the first update's link inputs")
    build.add_argument("--neverd", required=True, type=lambda s: Path(shutil.which(s) or s).absolute())
    build.add_argument("--tools", type=Path, required=True)
    build.add_argument("--original-tools", type=Path, help="fork tools used for the retained original")
    build.add_argument("--archive-tool", type=lambda s: Path(s).resolve(),
                       help="use llvm-ar to retain the startup object in a regular static library")
    args = parser.parse_args()
    root = args.root.resolve()
    profiles = [Profile(abi, little) for abi in ABIS for little in (False, True)]
    manifest = root / "programs.json"
    if args.operation == "build":
        new = tools_in(args.tools.resolve())
        old = tools_in(args.original_tools.resolve()) if args.original_tools else new
        results = {}
        for profile in profiles:
            out = root / profile.name
            out.mkdir(exist_ok=True, parents=True)
            with tempfile.TemporaryDirectory() as temp:
                results[profile.name] = build_profile(args, profile, old, new, Path(temp), out)
        encode(manifest, results)
    else:
        hashes = json.loads(manifest.read_text())
        results = {p.name: execute_profile(p, root / p.name, hashes[p.name], second_updates=args.second_updates)
                   for p in profiles}
        encode(root / "execution.json", results)


if __name__ == "__main__":
    main()
