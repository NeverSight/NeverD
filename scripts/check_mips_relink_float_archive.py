#!/usr/bin/env python3
"""Exercise the floating-point interface of archive members selected by a MIPS relink."""
import argparse
from dataclasses import replace
import json
from pathlib import Path
import stat
import tempfile

from check_mips_elf_relink import (
    ABIS, FIXTURES, MODES, Profile, c_target_flags, digest, encode, execute_image,
    inspect_elf, run, tools_in,
)

ENCODINGS = ("native", "full", "thin")
EXITS = {"original": 41, "section": 73, "inplace": 73}
SOURCES = FIXTURES / "float_archive"


def build(profile, caller_encoding, tools, cli, work, out, *, callee_encoding=None, compressed=(),
          original_tools=None):
    original_tools = original_tools or tools
    flags = [*c_target_flags(profile), "-c"]
    compiler = [original_tools.clang, *flags]
    if callee_encoding is None:
        callee_encoding = caller_encoding
    run([*compiler, SOURCES / "start.c", "-o", "start.o"], cwd=work)
    finish = (FIXTURES / "entry_exit.s").read_text().replace("EXIT_ISA", ".set " + profile.cpu)
    run([*compiler, "-x", "assembler", "-", "-o", "finish.o"],
        source=finish.replace("EXIT_NR", str(profile.exit_nr)), cwd=work)

    members = []
    for prefix, callee_fp in (("regular", "hard"), ("alternate", "soft")):
        names = ["-DVERIFY=" + prefix + "_path", "-DSELECT=" + prefix + "_pick"]
        for source, fp, encoding in (("caller", "hard", caller_encoding),
                                     ("select", callee_fp, callee_encoding)):
            obj = f"{prefix}-{source}.o"
            lto = [] if encoding == "native" else ["-flto=" + encoding]
            mode = ["-mips16"] if source in compressed else []
            run([*compiler, *lto, *mode, *names, "-m" + fp + "-float", SOURCES / (source + ".c"),
                 "-o", obj], cwd=work)
            members.append(obj)
    if "select" in compressed:
        run([*compiler, SOURCES / "return_double.s", "-o", "return_double.o"], cwd=work)
        members.append("return_double.o")
    ar = original_tools.clang.with_name("llvm-ar" + original_tools.clang.suffix)
    run([ar, "rcsD", "retained.a", *members], cwd=work)

    for obj, prefix, which in (("calc.o", "regular", 0), ("updated.o", "regular", 1),
                               ("incompatible.o", "alternate", 1)):
        clang = original_tools.clang if obj == "calc.o" else tools.clang
        run([clang, *flags, "-DVERIFY=" + prefix + "_path", "-DUPDATED=" + str(which),
             SOURCES / "calc.c", "-o", obj], cwd=work)
    (work / "base.ld").write_text("ENTRY(_start)\n")
    (work / "section.ld").write_text("ENTRY(_start)\nSECTIONS { .calc.update ALIGN(0x1000) :"
                                     " { *(.text.calc) } } INSERT AFTER .text;\n")
    retained = ["start.o", "finish.o", "retained.a"]
    manifest = {"objects": [*retained, "calc.o"], "original": "calc.o", "replacement": "updated.o",
                "function": "calc", "layout": "base.ld", "sectionLayout": "section.ld",
                "section": ".calc.update", "linuxPageSize": 65536}
    out.mkdir(parents=True, exist_ok=True)
    original = out / "original.elf"
    run([original_tools.lld, "-static", "-T", "base.ld", "-o", original, *retained, "calc.o"], cwd=work)
    hashes = {"original": digest(original)}
    for mode in MODES:
        layout = manifest["sectionLayout" if mode == "section" else "layout"]
        command = [cli, "patch", original, "--mode=" + mode, "--relink=build.json",
                   "--linker-path=" + str(tools.lld)]
        if original_tools.lld != tools.lld:
            command.append("--original-linker-path=" + str(original_tools.lld))
        output = out / (mode + ".elf")
        encode(work / "build.json", manifest)
        run([*command, "-o", output], cwd=work)
        run([tools.lld, "-static", "-T", layout, "-o", "direct.elf", *retained, "updated.o"], cwd=work)
        hashes[mode] = digest(output)
        if hashes[mode] != digest(work / "direct.elf"):
            raise ValueError(f"{profile.name} {caller_encoding}/{callee_encoding} {mode} "
                             "differs from the independent link")

        # Selecting the other member joins a hard-float caller to a soft-float callee.
        before = stat.S_IMODE(output.stat().st_mode)
        encode(work / "build.json", {**manifest, "replacement": "incompatible.o"})
        run([tools.lld, "-static", "-T", layout, "-o", "incompatible.elf", *retained, "incompatible.o"],
            error="floating point ABI", cwd=work)
        run([*command, "-o", output], error="floating point ABI", cwd=work)
        if digest(output) != hashes[mode] or stat.S_IMODE(output.stat().st_mode) != before:
            raise ValueError(f"{profile.name} {caller_encoding}/{callee_encoding} {mode} "
                             "lost the prior output")
    return hashes


def check_member_modes(image, compressed):
    symtab = image.get_section_by_name(".symtab")
    table = symtab.data()
    expected = {"regular_path": "caller" in compressed, "regular_pick": "select" in compressed}
    # Read st_other directly. The upper nibble carries the MIPS16 encoding.
    found = {sym.name: (table[i * symtab["sh_entsize"] + 13] & 0xf0) == 0xf0
             for i, sym in enumerate(symtab.iter_symbols()) if sym.name in expected}
    order = "little" if image.little_endian else "big"
    ases = int.from_bytes(image.get_section_by_name(".MIPS.abiflags").data()[12:16], order)
    if found != expected or not ases & 0x400:
        raise ValueError(f"Unexpected MIPS16 archive functions {found} or ASEs {ases:#x}")


def execute(profile, directory, hashes, *, compressed=()):
    from elftools.elf.elffile import ELFFile

    if compressed:
        profile = replace(profile, isa="mips16", o32_fp_abi="fpxx")
    records = {}
    for mode, expected in EXITS.items():
        path = directory / (mode + ".elf")
        if digest(path) != hashes[mode]:
            raise ValueError(f"Changed {path}")
        path.chmod(0o755)
        with path.open("rb") as src:
            image = ELFFile(src)
            placement = inspect_elf(image, profile, calc_isa="classic" if compressed else None)
            if compressed:
                check_member_modes(image, compressed)
            execute_image(path, image, profile, expected)
        records[mode] = {"sha256": hashes[mode], "exit": expected, "function": placement}
    if (records["section"]["function"]["section"] != ".calc.update"
            or records["inplace"]["function"] != records["original"]["function"]):
        raise ValueError(f"{profile.name} has an unexpected function location")
    return records


def cases(pairs, mips16):
    for abi in ABIS:
        for little in (False, True):
            profile = Profile(abi, little)
            for caller, callee in pairs:
                encoding = caller if caller == callee else f"{caller}-to-{callee}"
                yield f"{profile.name}/{encoding}", profile, caller, callee, ()
            if abi == "o32" and mips16:
                for release in (1, 2):
                    for members in (("caller",), ("select",), ("caller", "select")):
                        for caller, callee in pairs:
                            key = f"{profile.name}/mips16-r{release}-{'-'.join(members)}/{caller}-to-{callee}"
                            yield key, replace(profile, release=release), caller, callee, members


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="operation", required=True)
    build_parser = commands.add_parser("build")
    build_parser.add_argument("--tools", type=Path, required=True)
    build_parser.add_argument("--neverd", type=Path, required=True)
    build_parser.add_argument("--original-tools", type=Path,
                              help="fork tools that built the original ELF and retained archive")
    for command in (build_parser, commands.add_parser("execute")):
        command.add_argument("--root", type=Path, required=True)
        command.add_argument("--mixed-members", action="store_true",
                             help="include every ordered pair of caller and callee object formats")
        command.add_argument("--mips16", action="store_true",
                             help="also exercise o32 MIPS16 caller and callee archive members on R1 and R2")
    args = parser.parse_args()
    root = args.root.resolve()
    receipt = root / "programs.json"
    tools = tools_in(args.tools.resolve()) if args.operation == "build" else None
    original = tools_in(args.original_tools.resolve()) if tools and args.original_tools else tools
    hashes = None if args.operation == "build" else json.loads(receipt.read_bytes())
    rows = {}
    pairs = [(caller, callee) for caller in ENCODINGS for callee in ENCODINGS
             if args.mixed_members or caller == callee]
    for key, profile, caller, callee, compressed in cases(pairs, args.mips16):
        if args.operation == "build":
            with tempfile.TemporaryDirectory() as work:
                rows[key] = build(profile, caller, tools, args.neverd.resolve(), Path(work),
                                  root / key, callee_encoding=callee, compressed=compressed, original_tools=original)
        else:
            rows[key] = execute(profile, root / key, hashes[key], compressed=compressed)
    if hashes is not None and hashes.keys() != rows.keys():
        raise ValueError("The recorded and executed MIPS profiles differ")
    encode(receipt if hashes is None else root / "execution.json", rows)


if __name__ == "__main__":
    main()
