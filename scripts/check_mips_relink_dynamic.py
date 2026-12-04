#!/usr/bin/env python3
"""Rebuild interpreted MIPS executables and run them with their target glibc."""
import argparse
from dataclasses import replace
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

from check_mips_elf_relink import (ABIS, FIXTURES, MODES, Profile, c_target_flags, check_linux_page_updates,
                                  checked_mips_symbol, digest, encode, run, tools_in)
from mips_relink_shared_library import build_shared_library, execute_shared_library, retained_code_relocations


SHARED = "libarithmetic.so.1"
SOURCES = FIXTURES / "dynamic"


def glibc_loader(profile):
    libdir = {"o32": "lib", "n32": "lib32", "n64": "lib64"}[profile.abi]
    basename = "ld-linux-mipsn8.so.1" if profile.release == 6 else "ld.so.1"
    return libdir, basename


def calc_update_deltas(profile):
    # On microMIPS32 R2, +5 and +6 fit the six-byte function. +9 needs eight bytes.
    if profile.isa == "micromips" and profile.abi == "o32" and profile.release == 2:
        return 6, 9
    return 9, None


def build(profile, tools, cli, directory, sysroots, *, gc_sections=False, emit_relocs=False, update_tools=None):
    libdir, loader = glibc_loader(profile)
    interp = f"/{libdir}/{loader}"
    include_dir = sysroots / profile.linux_sysroot / "include"
    runtime = directory / libdir
    runtime.mkdir(parents=True, exist_ok=True)
    compiler = [tools.clang, *c_target_flags(replace(profile, isa="classic")), "-c"]
    function_compiler = [tools.clang, *c_target_flags(profile), "-c"]
    search = f"$ORIGIN/../{libdir}"
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        for name in (loader, "libc.so.6"):
            source = sysroots / profile.linux_sysroot / "dynamic" / name
            shutil.copyfile(source, work / name)
            shutil.copyfile(source, runtime / name)
        if gc_sections:
            run([*compiler, SOURCES / "unused.S", "-o", "unused.o"], cwd=work)
        for source, target in (("start.S", "start.o"), ("entry.c", "entry.o")):
            run([*compiler, SOURCES / source, "-o", target], cwd=work)
        # Retain a classic r25 caller for both classic and compressed DSOs.
        consumer_compiler = compiler if update_tools else function_compiler
        run([*consumer_compiler, "-DDELTA=5", SOURCES / "calc.c", "-o", "calc.o"], cwd=work)
        build_shared_library(compiler, tools.lld, cli, work, directory / "library",
                             SOURCES / "library.c", SHARED, libdir, loader,
                             weight_compiler=function_compiler, isa=profile.isa,
                             gc_sections=gc_sections, emit_relocs=emit_relocs,
                             include_dir=include_dir, update_tools=update_tools)
        if update_tools:
            return
        for source, target in (("app.c", "app.o"), ("library.c", "library.o")):
            run([*compiler, "-isystem", include_dir, SOURCES / source, "-o", target], cwd=work)
        fitting, larger = calc_update_deltas(profile)
        run([*function_compiler, f"-DDELTA={fitting}", SOURCES / "calc.c", "-o", "updated.o"], cwd=work)
        if larger is not None:
            run([*function_compiler, f"-DDELTA={larger}", SOURCES / "calc.c", "-o", "larger.o"], cwd=work)
        run([tools.lld, "-shared", "--soname", SHARED, "-o", SHARED, "library.o",
             "libc.so.6", loader], cwd=work)
        shutil.copyfile(work / SHARED, runtime / SHARED)

        for layout, section, place in (("base.ld", ".calc.base", "AFTER"),
                                       ("section.ld", ".calc.update", "BEFORE")):
            (work / layout).write_text(f"ENTRY(__start)\nSECTIONS {{ {section} : {{ *(.text.calc) }} }} "
                                       f"INSERT {place} .text;\n", encoding="utf-8")
        objects = ["start.o", "entry.o", "app.o", "calc.o", SHARED, "libc.so.6", loader]
        if gc_sections:
            objects.append("unused.o")
        manifest = dict(objects=objects, original="calc.o", replacement="updated.o", function="calc",
                        layout="base.ld", sectionLayout="section.ld", section=".calc.update",
                        linuxPageSize=4096, gcSections=gc_sections)
        if emit_relocs:
            manifest["emitRelocs"] = True
        path = work / "manifest.json"
        for kind in ("fixed", "pie"):
            dest = directory / kind
            dest.mkdir(exist_ok=True)
            flags = ["-pie", "-z", "now"] if kind == "pie" else ["--disable-new-dtags"]
            if gc_sections:
                flags.append("--gc-sections")
            if emit_relocs:
                flags.append("--emit-relocs")
            linker = [tools.lld, *flags, "-z", "origin", "--dynamic-linker", interp, "-rpath", search]
            original = dest / "original.elf"
            run([*linker, "-T", "base.ld", "-o", original, *objects], cwd=work)
            hashes = {"original": digest(original)}
            updates = [(mode, mode, "updated.o") for mode in MODES]
            if larger is not None:
                updates.append(("larger-section", "section", "larger.o"))
            for name, mode, replacement in updates:
                target = dest / f"{name}.elf"
                direct = work / "direct.elf"
                script = manifest["sectionLayout" if mode == "section" else "layout"]
                update = {**manifest, "replacement": replacement}
                run([*linker, "-T", script, "-o", direct,
                     *(replacement if n == "calc.o" else n for n in objects)], cwd=work)
                patch = [cli, "patch", original, f"--relink={path}", f"--linker-path={tools.lld}", "-o", target]
                command = [*patch, f"--mode={mode}"]
                hashes[name] = digest(direct)
                check_linux_page_updates(command, path, update, target, hashes[name])
                if name == "larger-section":
                    run([*patch, "--mode=inplace"], cwd=work, error="inplace function does not fit its original range")
                    if digest(target) != hashes[name]:
                        raise ValueError(f"{profile.name}/{kind} overwrote its growing section update")
                encode(path, {**manifest, "replacement": SHARED})
                run(command, cwd=work, error="expected a MIPS ELF relocatable object")
                if digest(target) != hashes[name]:
                    raise ValueError(f"{profile.name}/{kind}/{mode} lost its previous output")
            encode(dest / "hashes.json", hashes)


def glibc_cpu(profile):
    if profile.isa == "micromips":
        if profile.abi == "o32":
            return "microMIPS32R2-generic" if profile.release == 2 else "mips32r6-generic"
        return f"microMIPS64R{profile.release}-linux-test"
    if profile.release == 6:
        return "mips32r6-generic" if profile.abi == "o32" else "I6400"
    if profile.isa == "mips16":
        return "74Kf"
    return "24Kf" if profile.abi == "o32" else "MIPS64R2-generic"


def execute(profile, directory, micro_qemu_dir=None, *, gc_sections=False, emit_relocs=False, library_upgrades=False):
    from elftools.elf.elffile import ELFFile

    libdir, loader = glibc_loader(profile)
    qemu = profile.qemu
    if profile.isa == "micromips" and micro_qemu_dir is not None:
        qemu = micro_qemu_dir / qemu
    cpu = glibc_cpu(profile)
    interpreter_path = directory / libdir / loader
    interpreter_path.chmod(interpreter_path.stat().st_mode | 0o111)
    results = execute_shared_library(qemu, cpu, directory, SHARED, loader, isa=profile.isa,
                                     gc_sections=gc_sections, emit_relocs=emit_relocs, second_updates=library_upgrades)
    if library_upgrades:
        return results
    fitting, larger = calc_update_deltas(profile)
    deltas = {"original": 5, **dict.fromkeys(MODES, fitting)}
    if larger is not None:
        deltas["larger-section"] = larger
    for kind in ("fixed", "pie"):
        hashes = json.loads((directory / kind / "hashes.json").read_text(encoding="utf-8"))
        for mode, delta in deltas.items():
            path = directory / kind / f"{mode}.elf"
            if digest(path) != hashes[mode]:
                raise ValueError(f"{path} differs from the build host artifact")
            path.chmod(path.stat().st_mode | 0o111)
            with path.open("rb") as f:
                image = ELFFile(f)
                if gc_sections and image.get_section_by_name(".relink_unused") is not None:
                    raise ValueError(f"{path} retained its unreferenced input section")
                if emit_relocs:
                    table = retained_code_relocations(image, ".text")
                    symbols = image.get_section(table["sh_link"])
                    if not any(symbols.get_symbol(r["r_info_sym"]).name == "calc" for r in table.iter_relocations()):
                        raise ValueError(f"{path} lost the retained call to calc")
                interpreter, = image.iter_segments(type="PT_INTERP")
                dynamic, = image.iter_segments(type="PT_DYNAMIC")
                stack, = image.iter_segments(type="PT_GNU_STACK")
                needed = [e.needed for e in dynamic.iter_tags("DT_NEEDED")]
                tag = "DT_RUNPATH" if kind == "pie" else "DT_RPATH"
                search, = dynamic.iter_tags(tag)
                path_value = search.runpath if kind == "pie" else search.rpath
                flags, = dynamic.iter_tags("DT_FLAGS")
                calc, _ = checked_mips_symbol(image, image.get_section_by_name(".symtab"), "calc", profile.isa)
                section = image.get_section(calc["st_shndx"]).name
                expected_section = ".calc.update" if mode in ("section", "larger-section") else ".calc.base"
                if (image["e_type"] != ("ET_DYN" if kind == "pie" else "ET_EXEC")
                        or image.little_endian != profile.little or image.elfclass != (64 if profile.abi == "n64" else 32)
                        or interpreter.get_interp_name() != f"/{libdir}/{loader}"
                        or needed != [SHARED, "libc.so.6", loader] or path_value != f"$ORIGIN/../{libdir}"
                        or not flags["d_val"] & 1 or bool(flags["d_val"] & 8) != (kind == "pie")
                        or stack["p_flags"] & 1 or section != expected_section):
                    raise ValueError(f"{path} has an unexpected runtime contract")
            for binding in ("lazy", "now"):
                policy = ["-E", "LD_BIND_NOW=1"] if binding == "now" else ["-U", "LD_BIND_NOW"]
                result = subprocess.run([qemu, "-cpu", cpu, "-L", directory, *policy, path, "MIPS"],
                                        capture_output=True, timeout=60)
                expected = 3 * (2 + delta) + 2
                if (result.returncode != expected or result.stdout != b"MIPS dynamic runtime\n" or result.stderr):
                    raise ValueError(f"{path}/{binding} returned {result.returncode}, "
                                     f"stdout={result.stdout!r}, stderr={result.stderr!r}")
                results[f"{kind}/{mode}/{binding}"] = result.returncode
    return results


def dynamic_profiles(releases, all_micromips=False):
    for release in releases:
        for abi in ABIS:
            for little in (False, True):
                profile = Profile(abi, little, release=release, c_pic=True)
                name = f"r{release}-{profile.name}"
                yield name, profile
                if abi == "o32" and release == 2:
                    yield f"{name}-mips16", replace(profile, isa="mips16")
                if all_micromips or (abi == "o32" and release == 6):
                    yield f"{name}-micromips", replace(profile, isa="micromips")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    builder = sub.add_parser("build")
    builder.add_argument("--tools", required=True, type=Path)
    builder.add_argument("--original-tools", type=Path,
                         help="build with this fork, use --tools for updates, and restore the original library")
    builder.add_argument("--neverd", required=True, type=Path)
    builder.add_argument("--sysroots", required=True, type=Path)
    builder.add_argument("--all-micromips", action="store_true", help="include microMIPS on all three ABIs")
    runner = sub.add_parser("execute")
    runner.add_argument("--library-upgrades", action="store_true",
                        help="execute the update and rollback sequences produced with --original-tools")
    runner.add_argument("--micro-qemu-dir", type=Path,
                        help="run all microMIPS profiles with the supplemental Linux-user interpreters")
    for cmd in (builder, runner):
        cmd.add_argument("--root", required=True, type=Path)
        cmd.add_argument("--upgrade-isas", nargs="+", choices=("classic", "micromips", "mips16"), default=("micromips",),
                         help="instruction encodings for consecutive library updates (default: micromips)")
        cmd.add_argument("--gc-releases", nargs="+", type=int, choices=(2, 6), default=(),
                         help="use --gc-sections for these ISA releases")
        cmd.add_argument("--emit-relocs", action="store_true", help="retain final static relocation records")
        cmd.add_argument("--releases", nargs="+", type=int, choices=(2, 6), default=(2, 6))
    args = parser.parse_args()
    root = args.root.resolve()
    results = {}
    if args.action == "build":
        tools = tools_in(args.tools.resolve())
        original = tools_in(args.original_tools.resolve()) if args.original_tools else None
        library_upgrades = original is not None
        all_micromips = args.all_micromips
    else:
        library_upgrades = args.library_upgrades
        all_micromips = args.micro_qemu_dir is not None
    for name, profile in dynamic_profiles(args.releases, library_upgrades or all_micromips):
        if library_upgrades and profile.isa not in args.upgrade_isas:
            continue
        directory = root / name
        gc_sections = profile.release in args.gc_releases
        if args.action == "build":
            build(profile, original or tools, args.neverd.resolve(), directory, args.sysroots.resolve(),
                  gc_sections=gc_sections, emit_relocs=args.emit_relocs, update_tools=tools if original else None)
        else:
            results[name] = execute(profile, directory, args.micro_qemu_dir,
                                    gc_sections=gc_sections, emit_relocs=args.emit_relocs, library_upgrades=library_upgrades)
    if args.action == "execute":
        encode(root / "execution.json", results)


if __name__ == "__main__":
    main()
