#!/usr/bin/env python3
"""Relink native MIPS objects with Full LTO and ThinLTO archive members."""
import argparse
from dataclasses import replace
import json
from pathlib import Path
import subprocess
import tempfile

from check_mips_elf_relink import (ABIS, FIXTURES, MODES, STATIC_PIE_LINK_FLAGS, Profile, c_target_flags, calculator,
                                   compile_arithmetic_object, digest, encode, run, tools_in)
from check_mips_relink_static_pie import execute_profile, startup_with_pc


def compile_bitcode(compiler, lto, source, output, work):
    run([*compiler, "-flto=" + lto, "-x", "c", "-", "-c", "-o", output], source=source, cwd=work)
    with (work / output).open("rb") as stream:
        if stream.read(4) != b"BC\xc0\xde":
            raise ValueError(f"{output} is not LLVM bitcode")


def compile_second_member(compiler, lto, adjustment, work):
    other = "thin" if lto == "full" else "full"
    source = f"unsigned half_plus_eight(unsigned x) {{ return (x >> 1) + {adjustment}; }}"
    compile_bitcode(compiler, other, source, "second.o", work)


def write_members(ar, archive_format, members, work):
    fmt = "gnu" if archive_format == "gnu-no-index" else archive_format
    operation = "rcSD" if archive_format == "gnu-no-index" else "rcsD"
    run([ar, "--format=" + fmt, operation, "library.a", *members], cwd=work)


def member_hashes(ar, work, members, archive_format):
    archive = work / "library.a"
    listing = subprocess.check_output([ar, "t", archive], text=True, timeout=60).splitlines()
    if listing != members:
        raise ValueError(f"Unexpected archive member order {listing}")
    with tempfile.TemporaryDirectory(dir=work) as tmp:
        run([ar, "x", archive], cwd=tmp)
        for name in members:
            expected = (work / name).read_bytes()
            if archive_format == "darwin":
                # llvm-ar includes the eight-byte alignment padding in the member size.
                expected += b"\n" * (-len(expected) % 8)
            if (Path(tmp) / name).read_bytes() != expected:
                raise ValueError(f"Archived {name} differs from its compiler output")
        return {name: digest(Path(tmp) / name) for name in members}


def refresh_member(work, compiler, lto, members, archive_format):
    ar = compiler[0].with_name("llvm-ar" + compiler[0].suffix)
    original = member_hashes(ar, work, members, archive_format)
    compile_second_member(compiler, lto, 8, work)
    write_members(ar, archive_format, ["second.o"], work)
    updated = member_hashes(ar, work, members, archive_format)
    if {name for name in members if original[name] != updated[name]} != {"second.o"}:
        raise ValueError("The archive did not retain the other members while replacing second.o")
    return {"original": original, "updated": updated}


def build_library(work, compiler, lto, member, args):
    compile_bitcode(compiler, lto, "extern void missing(void); void unused(void) { missing(); }", "unused.o", work)
    extracted = [("start.o", f"library.a({member})", "add_nine")]
    if args.mixed_archive:
        compile_bitcode(compiler, lto, "unsigned twice_plus_two(unsigned x) { return 2u * x + 2; }", "first.o", work)
        compile_second_member(compiler, lto, 7 if args.refresh_member else 8, work)
        # Both bitcode members precede the native caller that makes them live.
        members = ["second.o", "unused.o", "first.o", member]
        extracted.extend([(f"library.a({member})", "library.a(first.o)", "twice_plus_two"),
                          (f"library.a({member})", "library.a(second.o)", "half_plus_eight")])
    else:
        compile_bitcode(compiler, lto, "unsigned add_nine(unsigned x) { return x + 9; }", member, work)
        members = [member, "unused.o"]
    ar = compiler[0].with_name("llvm-ar" + compiler[0].suffix)
    (work / "library.a").unlink(missing_ok=True)
    write_members(ar, args.archive_format, members, work)
    return sorted(extracted), members


def build_profile(profile, tools, archive_tools, args, work, root, original_tools=None):
    original_tools = original_tools or tools
    # The final exit code checks both the bitcode callee and the three native calls.
    total = "    addu $4, $16, $2"
    start = startup_with_pc(profile).replace(total, total + "\n    bal add_nine\n    nop\n    addiu $4, $2, -9")
    if args.gc_sections:
        start += ('\n.section .gc_unused,"a",@progbits\n.byte 0x12, 0x34\n'
                  '.section .gc_retained,"a",@progbits\n.byte 0x56, 0x78\n')
    run([original_tools.mc, "-filetype=obj", f"-triple={profile.triple}", f"-mcpu={profile.cpu}",
         f"-target-abi={profile.abi}", "-o", "start.o", "-"], source=start, cwd=work)
    if not args.lto_function:
        for name, updated, producer in (("calc.o", False, original_tools), ("changed.o", True, tools)):
            compile_arithmetic_object(producer, work, profile, name, calculator(profile, updated), pic=True)
    base_layout = "ENTRY(_start)\n"
    if args.gc_sections:
        base_layout += "SECTIONS { .gc_retained : { KEEP(*(.gc_retained)) } } INSERT AFTER .text;\n"
    (work / "base.ld").write_text(base_layout)
    (work / "section.ld").write_text(base_layout + "SECTIONS { .calc.update ALIGN(0x1000) :"
                                     " { *(.text.calc) } } INSERT AFTER .text;\n")
    manifest = {"objects": ["start.o", "calc.o", "library.a"], "original": "calc.o", "replacement": "changed.o",
                "function": "calc", "layout": "base.ld", "sectionLayout": "section.ld",
                "section": ".calc.update", "linuxPageSize": 65536}
    if args.gc_sections:
        manifest["gcSections"] = True
    if args.emit_relocs:
        manifest["emitRelocs"] = True
    omissions = []
    for field, filename in (("gcSections", "without-gc.json"), ("emitRelocs", "without-relocs.json")):
        if field in manifest:
            encode(work / filename, {key: value for key, value in manifest.items() if key != field})
            omissions.append("--relink=" + filename)
    encode(work / "build.json", manifest)
    c_flags = c_target_flags(replace(profile, c_pic=True))
    archive_compiler = [archive_tools.clang, *c_flags]
    replay_args = [f"--original-linker-path={original_tools.lld}"] if original_tools.lld != tools.lld else []
    member = "add.o" if args.archive_format == "gnu" else "retained arithmetic member.o"
    if args.mixed_archive:
        bridge = (FIXTURES / "lto_archive_calls.s").read_text()
        # n32 and n64 both preserve the complete 64-bit return address.
        adjust, save, restore = ("addiu", "sw", "lw") if profile.abi == "o32" else ("daddiu", "sd", "ld")
        bridge = bridge.replace("ADJUST", adjust).replace("SAVE", save).replace("RESTORE", restore)
        run([archive_tools.mc, "-filetype=obj", f"-triple={profile.triple}", f"-mcpu={profile.cpu}",
             f"-target-abi={profile.abi}", "-o", member, "-"], source=bridge, cwd=work)
    results = {}
    for lto in ("full", "thin"):
        if args.lto_function:
            for output, adjustment, producer in (("calc.o", 3, original_tools), ("changed.o", 7, tools)):
                source = ('__attribute__((noinline,section(".text.calc"))) unsigned calc(unsigned x) '
                          f'{{ return x * 2u + {adjustment}u; }} const unsigned neighbor = 12345;')
                compile_bitcode([producer.clang, *c_flags], lto, source, "function.bc", work)
                run([producer.lld, "-r", "-o", output, "function.bc"], cwd=work)
        expected, members = build_library(work, archive_compiler, lto, member, args)
        link_flags = []
        if args.gc_sections:
            link_flags.append("--gc-sections")
        if args.emit_relocs:
            link_flags.append("--emit-relocs")
        shapes = (("fixed", ["-static", *link_flags]), ("pie", [*STATIC_PIE_LINK_FLAGS, *link_flags]))
        if args.refresh_member:
            for shape, flags in shapes:
                run([original_tools.lld, *flags, "-T", "base.ld", "-o", f"stale-{shape}.elf",
                     *manifest["objects"]], cwd=work)
            member_hashes = refresh_member(work, [tools.clang, *c_flags], lto, members, args.archive_format)
            evidence = root / "members" / profile.name
            evidence.mkdir(parents=True, exist_ok=True)
            encode(evidence / (lto + ".json"), member_hashes)

        for shape, flags in shapes:
            variant = f"{lto}-{shape}"
            out = root / variant / profile.name
            out.mkdir(parents=True, exist_ok=True)
            original = out / "original.elf"
            run([original_tools.lld, *flags, "-T", "base.ld", "--why-extract=members.tsv",
                 "-o", original, *manifest["objects"]], cwd=work)
            rows = (work / "members.tsv").read_text().splitlines()[1:]
            selected = sorted(tuple(line.split("\t")) for line in rows)
            if selected != expected:
                raise ValueError(f"{profile.name}: {variant} selected {selected}")
            hashes = {"original": digest(original)}
            for mode in MODES:
                layout = manifest["layout" if mode == "inplace" else "sectionLayout"]
                direct = work / "direct.elf"
                run([tools.lld, *flags, "-T", layout, "-o", direct, "start.o", "changed.o", "library.a"], cwd=work)
                output = out / (mode + ".elf")
                options = [f"--mode={mode}", *replay_args, f"--linker-path={tools.lld}", "-o", output]
                run([args.neverd, "patch", original, "--relink=build.json", *options], cwd=work)
                hashes[mode] = digest(output)
                if hashes[mode] != digest(direct):
                    raise ValueError(f"{profile.name}: {variant} {mode} differs from independent LLD output")
                for omission in omissions:
                    permissions = output.stat().st_mode
                    run([args.neverd, "patch", original, omission, *options],
                        cwd=work, error="original objects and layout do not reproduce the input ELF")
                    if digest(output) != hashes[mode] or output.stat().st_mode != permissions:
                        raise ValueError(f"{profile.name}: {omission} changed the existing output")
                if args.refresh_member:
                    permissions = output.stat().st_mode
                    run([args.neverd, "patch", f"stale-{shape}.elf", "--relink=build.json", *options], cwd=work,
                        error="original objects and layout do not reproduce the input ELF")
                    if digest(output) != hashes[mode] or output.stat().st_mode != permissions:
                        raise ValueError(f"{profile.name}: stale archive inputs changed the {mode} output")
            results[variant] = hashes
    return results


def check_call_relocations(elf, abi, mode):
    # The three BALs emitted by startup_with_pc retain PC16 references to calc.
    # MIPS o32 stores these in REL, and n32 and n64 store them in RELA.
    kind = "rel" if abi == "o32" else "rela"
    relocs = elf.get_section_by_name(f".{kind}.text")
    if relocs is None or relocs["sh_type"] != "SHT_" + kind.upper() or relocs["sh_flags"] & 2:
        raise ValueError(f"{abi} {mode}: missing static .{kind}.text")
    text = elf.get_section(relocs["sh_info"])
    symbols = elf.get_section(relocs["sh_link"])
    if text.name != ".text" or symbols["sh_type"] != "SHT_SYMTAB":
        raise ValueError(f"{abi} {mode}: incorrect section link in {relocs.name}")
    data = text.data()
    calls = set()
    for relocation in relocs.iter_relocations():
        symbol = symbols.get_symbol(relocation["r_info_sym"])
        if symbol.name != "calc":
            continue
        section = elf.get_section(symbol["st_shndx"])
        address = relocation["r_offset"]
        offset = address - text["sh_addr"]
        if (relocation["r_info_type"] != 10 or not 0 <= offset <= len(data) - 4 or
                section.name != (".calc.update" if mode == "section" else ".text")):
            raise ValueError(f"{abi} {mode}: invalid R_MIPS_PC16 reference to calc at {address:#x}")
        word = int.from_bytes(data[offset:offset + 4], "little" if elf.little_endian else "big")
        displacement = (word & 0x7fff) - (word & 0x8000)
        if word >> 16 != 0x0411 or address + 4 + 4 * displacement != symbol["st_value"]:
            raise ValueError(f"{abi} {mode}: branch at {address:#x} misses the recorded calc symbol")
        calls.add(address)
    if len(calls) != 3:
        raise ValueError(f"{abi} {mode}: expected three relocated calls to calc, found {len(calls)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="operation", required=True)
    build = commands.add_parser("build")
    execute = commands.add_parser("execute")
    for command in (build, execute):
        command.add_argument("--root", type=Path, required=True)
        command.add_argument("--abis", nargs="+", choices=tuple(ABIS), default=tuple(ABIS))
        command.add_argument("--emit-relocs", action="store_true",
                             help="Check final links that retain static relocations")
        command.add_argument("--gc-sections", action="store_true",
                             help="Check a link that discards unreferenced sections and honors a linker-script KEEP")
    build.add_argument("--tools", type=Path, required=True)
    build.add_argument("--original-tools", type=Path,
                       help="Build and reproduce the original ELF with this fork toolchain")
    build.add_argument("--archive-tools", type=Path,
                       help="Use this fork's Clang, llvm-mc and llvm-ar to build the retained library")
    build.add_argument("--archive-format", choices=("gnu", "gnu-no-index", "bsd", "darwin"), default="gnu")
    build.add_argument("--neverd", type=Path, required=True)
    build.add_argument("--mixed-archive", action="store_true",
                       help="Exercise a native archive member that calls Full LTO and ThinLTO members")
    build.add_argument("--refresh-member", action="store_true",
                       help="Update one selected member of the mixed archive with the current fork")
    build.add_argument("--lto-function", action="store_true",
                       help="Compile the selected function with LTO and retain its ld.lld -r object")
    args = parser.parse_args()
    root = args.root.resolve()
    programs = root / "programs.json"
    profiles = [Profile(abi, little) for abi in args.abis for little in (False, True)]
    if args.operation == "build":
        args.mixed_archive = args.mixed_archive or args.refresh_member
        tools = tools_in(args.tools.resolve())
        original_tools = tools_in(args.original_tools.resolve()) if args.original_tools else tools
        archive_tools = tools_in(args.archive_tools.resolve()) if args.archive_tools else original_tools
        args.neverd = args.neverd.absolute()
        records = {}
        for profile in profiles:
            with tempfile.TemporaryDirectory() as tmp:
                records[profile.name] = build_profile(profile, tools, archive_tools, args, Path(tmp), root, original_tools)
        encode(programs, records)
    else:
        from elftools.elf.elffile import ELFFile

        hashes = json.loads(programs.read_bytes())
        if set(hashes) != {profile.name for profile in profiles}:
            raise ValueError("The built MIPS profiles differ from the requested execution profiles")
        records = {}
        for profile in profiles:
            records[profile.name] = {}
            for lto in ("full", "thin"):
                for shape in ("fixed", "pie"):
                    variant = f"{lto}-{shape}"
                    records[profile.name][variant] = execute_profile(
                        profile, root / variant / profile.name, hashes[profile.name][variant], static_pie=shape == "pie")
                    if args.gc_sections or args.emit_relocs:
                        for mode in ("original", *MODES):
                            with (root / variant / profile.name / (mode + ".elf")).open("rb") as stream:
                                elf = ELFFile(stream)
                                if args.emit_relocs:
                                    check_call_relocations(elf, profile.abi, mode)
                                if not args.gc_sections:
                                    continue
                                kept = elf.get_section_by_name(".gc_retained")
                                if not kept or kept.data() != b"\x56\x78" or elf.get_section_by_name(".gc_unused"):
                                    raise ValueError(f"{profile.name}: {variant} {mode} collected the wrong sections")
        encode(root / "execution.json", records)


if __name__ == "__main__":
    main()
