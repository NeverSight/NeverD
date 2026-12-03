#!/usr/bin/env python3
"""Rebuild interpreted MIPS executables and run them with their target glibc."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

from check_mips_elf_relink import ABIS, FIXTURES, MODES, Profile, c_target_flags, digest, encode, run, tools_in
from mips_relink_shared_library import build_shared_library, execute_shared_library


SHARED = "libarithmetic.so.1"
SOURCES = FIXTURES / "dynamic"


def glibc_loader(profile):
    libdir = {"o32": "lib", "n32": "lib32", "n64": "lib64"}[profile.abi]
    basename = "ld-linux-mipsn8.so.1" if profile.release == 6 else "ld.so.1"
    return libdir, basename


def build(profile, tools, cli, directory, sysroots):
    libdir, loader = glibc_loader(profile)
    interp = f"/{libdir}/{loader}"
    runtime = directory / libdir
    runtime.mkdir(parents=True, exist_ok=True)
    compiler = [tools.clang, *c_target_flags(profile), "-c"]
    search = f"$ORIGIN/../{libdir}"
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        for name in (loader, "libc.so.6"):
            source = sysroots / profile.linux_sysroot / "dynamic" / name
            shutil.copyfile(source, work / name)
            shutil.copyfile(source, runtime / name)
        for source, target, flags in (("start.S", "start.o", []), ("app.c", "app.o", []),
                                      ("library.c", "library.o", []), ("calc.c", "calc.o", ["-DDELTA=5"]),
                                      ("calc.c", "updated.o", ["-DDELTA=9"])):
            run([*compiler, *flags, SOURCES / source, "-o", target], cwd=work)
        run([tools.lld, "-shared", "--soname", SHARED, "-o", SHARED, "library.o",
             "libc.so.6", loader], cwd=work)
        shutil.copyfile(work / SHARED, runtime / SHARED)

        for layout, section, place in (("base.ld", ".calc.base", "AFTER"),
                                       ("section.ld", ".calc.update", "BEFORE")):
            (work / layout).write_text(f"ENTRY(__start)\nSECTIONS {{ {section} : {{ *(.text.calc) }} }} "
                                       f"INSERT {place} .text;\n", encoding="utf-8")
        objects = ["start.o", "app.o", "calc.o", SHARED, "libc.so.6", loader]
        manifest = dict(objects=objects, original="calc.o", replacement="updated.o", function="calc",
                        layout="base.ld", sectionLayout="section.ld", section=".calc.update", linuxPageSize=4096)
        path = work / "manifest.json"
        encode(path, manifest)
        for kind in ("fixed", "pie"):
            dest = directory / kind
            dest.mkdir(exist_ok=True)
            flags = ["-pie", "-z", "now"] if kind == "pie" else ["--disable-new-dtags"]
            linker = [tools.lld, *flags, "-z", "origin", "--dynamic-linker", interp, "-rpath", search]
            original = dest / "original.elf"
            run([*linker, "-T", "base.ld", "-o", original, *objects], cwd=work)
            hashes = {"original": digest(original)}
            for mode in MODES:
                target = dest / f"{mode}.elf"
                direct = work / "direct.elf"
                script = manifest["sectionLayout" if mode == "section" else "layout"]
                run([*linker, "-T", script, "-o", direct,
                     *("updated.o" if n == "calc.o" else n for n in objects)], cwd=work)
                command = [cli, "patch", original, f"--relink={path}", f"--mode={mode}",
                           f"--linker-path={tools.lld}", "-o", target]
                run(command, cwd=work)
                hashes[mode] = digest(target)
                if hashes[mode] != digest(direct):
                    raise ValueError(f"{profile.name}/{kind}/{mode} differs from its direct link")
                encode(path, {**manifest, "replacement": SHARED})
                run(command, cwd=work, error="expected a MIPS ELF relocatable object")
                encode(path, manifest)
                if digest(target) != hashes[mode]:
                    raise ValueError(f"{profile.name}/{kind}/{mode} lost its previous output")
            encode(dest / "hashes.json", hashes)
        build_shared_library(compiler, tools.lld, cli, work, directory / "library",
                             SOURCES / "library.c", SHARED, libdir, loader)


def execute(profile, directory):
    from elftools.elf.elffile import ELFFile

    libdir, loader = glibc_loader(profile)
    if profile.release == 6:
        cpu = "mips32r6-generic" if profile.abi == "o32" else "I6400"
    else:
        cpu = "24Kf" if profile.abi == "o32" else "MIPS64R2-generic"
    results = {}
    interpreter_path = directory / libdir / loader
    interpreter_path.chmod(interpreter_path.stat().st_mode | 0o111)
    for kind in ("fixed", "pie"):
        hashes = json.loads((directory / kind / "hashes.json").read_text(encoding="utf-8"))
        for mode in ("original", *MODES):
            path = directory / kind / f"{mode}.elf"
            if digest(path) != hashes[mode]:
                raise ValueError(f"{path} differs from the build host artifact")
            path.chmod(path.stat().st_mode | 0o111)
            with path.open("rb") as f:
                image = ELFFile(f)
                interpreter, = image.iter_segments(type="PT_INTERP")
                dynamic, = image.iter_segments(type="PT_DYNAMIC")
                stack, = image.iter_segments(type="PT_GNU_STACK")
                needed = [e.needed for e in dynamic.iter_tags("DT_NEEDED")]
                tag = "DT_RUNPATH" if kind == "pie" else "DT_RPATH"
                search, = dynamic.iter_tags(tag)
                path_value = search.runpath if kind == "pie" else search.rpath
                flags, = dynamic.iter_tags("DT_FLAGS")
                calc, = image.get_section_by_name(".symtab").get_symbol_by_name("calc")
                section = image.get_section(calc["st_shndx"]).name
                if (image["e_type"] != ("ET_DYN" if kind == "pie" else "ET_EXEC")
                        or image.little_endian != profile.little or image.elfclass != (64 if profile.abi == "n64" else 32)
                        or interpreter.get_interp_name() != f"/{libdir}/{loader}"
                        or needed != [SHARED, "libc.so.6", loader] or path_value != f"$ORIGIN/../{libdir}"
                        or not flags["d_val"] & 1 or bool(flags["d_val"] & 8) != (kind == "pie")
                        or stack["p_flags"] & 1 or section != (".calc.update" if mode == "section" else ".calc.base")):
                    raise ValueError(f"{path} has an unexpected runtime contract")
            for binding in ("lazy", "now"):
                policy = ["-E", "LD_BIND_NOW=1"] if binding == "now" else ["-U", "LD_BIND_NOW"]
                result = subprocess.run([profile.qemu, "-cpu", cpu, "-L", directory, *policy, path, "MIPS"],
                                        capture_output=True, timeout=60)
                expected = 23 if mode == "original" else 35
                if (result.returncode != expected or result.stdout != b"MIPS dynamic runtime\n" or result.stderr):
                    raise ValueError(f"{path}/{binding} returned {result.returncode}, "
                                     f"stdout={result.stdout!r}, stderr={result.stderr!r}")
                results[f"{kind}/{mode}/{binding}"] = result.returncode
    results.update(execute_shared_library(profile.qemu, cpu, directory, SHARED, loader))
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    builder = sub.add_parser("build")
    builder.add_argument("--tools", required=True, type=Path)
    builder.add_argument("--neverd", required=True, type=Path)
    builder.add_argument("--sysroots", required=True, type=Path)
    for cmd in (builder, sub.add_parser("execute")):
        cmd.add_argument("--root", required=True, type=Path)
        cmd.add_argument("--releases", nargs="+", type=int, choices=(2, 6), default=(2, 6))
    args = parser.parse_args()
    root = args.root.resolve()
    results = {}
    for release in args.releases:
        for abi in ABIS:
            for little in (False, True):
                profile = Profile(abi, little, release=release, c_pic=True)
                name = f"r{release}-{profile.name}"
                directory = root / name
                if args.action == "build":
                    build(profile, tools_in(args.tools.resolve()), args.neverd.resolve(),
                          directory, args.sysroots.resolve())
                else:
                    results[name] = execute(profile, directory)
    if args.action == "execute":
        encode(root / "execution.json", results)


if __name__ == "__main__":
    main()
