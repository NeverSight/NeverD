#!/usr/bin/env python3
"""Relink source-owned freestanding MIPS programs and boot them on QEMU boards."""

import argparse
import json
from pathlib import Path
import shutil
import stat
import tempfile

from check_mips_elf_relink import ABIS, FIXTURES, MODES, Profile, digest, encode, run, verify_elf_profile

SOURCES = FIXTURES / "board_copy"
ROM, OTHER_ROM, RAM = 0x480000, 0x590000, 0x510000
EXITS = {"original": 41, "section": 73, "inplace": 73, "moved-section": 73, "moved-direct": 73,
         "skip-original": 119, "skip-section": 119, "skip-inplace": 119}


def build_profile(args, profile, work, out):
    abi = {"o32": "32", "n32": "n32", "n64": "64"}[profile.abi]
    triple = profile.triple.split("-")[0] + "-unknown-none-elf"
    cpu = f"mips{profile.release_isa_bits}" if args.mixed_cpu else profile.cpu
    cc = [args.clang, "--target=" + triple, "-march=" + cpu, "-mabi=" + abi, "-mno-abicalls",
          "-fno-pic", "-ffreestanding", "-fno-stack-protector", "-G0", "-O2", "-c"]
    run([*cc, SOURCES / "startup.S", "-o", "startup.o"], cwd=work)
    cflags = [*cc, "-flto=" + args.lto] if args.lto else cc
    members = ["driver.o"]
    if args.mixed_cpu:
        run([*cflags, "-march=" + profile.cpu, SOURCES / "rotate.c", "-o", "rotate.o"], cwd=work)
        # This R6 member stays dormant until a replacement references it.
        run([*cflags, f"-march=mips{profile.release_isa_bits}r6", "-mnan=2008",
             "-Dboard_rotate=board_rotate_r6", SOURCES / "rotate.c", "-o", "rotate-r6.o"], cwd=work)
        members.extend(("rotate.o", "rotate-r6.o"))
    driver = "driver.a" if args.lto or args.mixed_cpu else "driver.o"
    def compile_calc(name, delta, address, *flags):
        output = "calc.bc" if args.lto else name
        run([*cflags, f"-DDELTA={delta}", f"-DROM_ORIGIN={address:#x}", *flags,
             SOURCES / "calc.c", "-o", output], cwd=work)
        if args.lto:
            run([args.lld, "-r", "-o", name, output], cwd=work)

    for name, delta, address in (("calc.o", 73, ROM), ("updated.o", 105, ROM), ("moved.o", 105, OTHER_ROM)):
        compile_calc(name, delta, address)
    if args.mixed_cpu:
        compile_calc("needs-r6.o", 105, ROM, "-DREQUIRE_R6")
    template = (SOURCES / "layout.ld.in").read_text()
    base = template.replace("ORIGINAL_CALC", "*(.text.calc)").replace("REPLACEMENT_SECTION", "")
    section = template.replace("ORIGINAL_CALC", "").replace(
        "REPLACEMENT_SECTION", ".calc.update ALIGN(256) : { *(.text.calc) } :code")
    (work / "base.ld").write_text(base)
    (work / "section.ld").write_text(section)
    manifest = dict(objects=["startup.o", driver, "calc.o"], original="calc.o", replacement="updated.o",
                    function="calc", layout="base.ld", sectionLayout="section.ld", section=".calc.update")

    def link(script, obj, output):
        run([args.lld, "-static", "-T", script, "-o", output, "startup.o", driver, obj], cwd=work)

    def patch(mode, output, original, error=None):
        run([args.neverd, "patch", original, "--relink=manifest.json", f"--linker-path={args.lld}",
             f"--mode={mode}", "-o", output], cwd=work, error=error)

    def refuse(mode, original, error):
        output = work / "prior.elf"
        output.write_bytes(b"existing executable\n")
        output.chmod(0o751)
        permissions = stat.S_IMODE(output.stat().st_mode)
        patch(mode, output, original, error)
        if output.read_bytes() != b"existing executable\n" or stat.S_IMODE(output.stat().st_mode) != permissions:
            raise ValueError(f"{profile.name}: {mode} rejection changed the destination")

    reference = work / "reference.elf"
    # Keep the copy-enabled driver for the physical-address checks below.
    for copy, prefix in ((0, "skip-"), (1, "")):
        run([*cflags, f"-DCOPY_DATA={copy}", f"-DBOARD_MIXED_CPU={int(args.mixed_cpu)}",
             SOURCES / "driver.c", "-o", "driver.o"], cwd=work)
        if driver == "driver.a":
            ar = args.clang.with_name("llvm-ar" + args.clang.suffix)
            run([ar, "rcsD", driver, *members], cwd=work)
        original = out / (prefix + "original.elf")
        link("base.ld", "calc.o", original)
        encode(work / "manifest.json", manifest)
        for mode in MODES:
            output = out / (prefix + mode + ".elf")
            patch(mode, output, original)
            link("section.ld" if mode == "section" else "base.ld", "updated.o", reference)
            if digest(output) != digest(reference):
                raise ValueError(f"{profile.name}: {output.name} differs from the independent link")

    original = out / "original.elf"
    # Keep the startup code and symbols identical so the stale original differs solely in p_paddr.
    stale = base.replace("AT(table_lma)", f"AT({OTHER_ROM:#x})").replace("LOADADDR(.copy)", hex(ROM))
    (work / "stale.ld").write_text(stale)
    link("stale.ld", "calc.o", reference)
    valid, invalid = original.read_bytes(), reference.read_bytes()
    if len(valid) != len(invalid) or sum(a != b for a, b in zip(valid, invalid)) != 1:
        raise ValueError(f"{profile.name}: the stale original does not isolate the differing header byte")
    encode(work / "manifest.json", {**manifest, "layout": "stale.ld"})
    for mode in MODES:
        refuse(mode, original, "do not reproduce")

    encode(work / "manifest.json", {**manifest, "replacement": "moved.o"})
    patch("section", out / "moved-section.elf", original)
    link("section.ld", "moved.o", reference)
    if digest(out / "moved-section.elf") != digest(reference):
        raise ValueError(f"{profile.name}: section did not reproduce the moved physical load")
    link("base.ld", "moved.o", out / "moved-direct.elf")
    refuse("inplace", original, "entry or load layout")
    if args.mixed_cpu:
        encode(work / "manifest.json", {**manifest, "replacement": "needs-r6.o"})
        diagnostic = "incompatible MIPS ISA" if args.lto == "full" else "incompatible target ISA"
        for mode in MODES:
            refuse(mode, original, diagnostic)
    return {case: digest(out / (case + ".elf")) for case in EXITS}


def execute_profile(profile, directory, hashes):
    from elftools.elf.elffile import ELFFile

    wide = profile.abi != "o32" or profile.gp64_o32
    engine = "qemu-system-mips" + ("64" if wide else "") + ("el" if profile.little else "")
    cpu = "MIPS64R2-generic" if wide else "24Kf"
    if hashes.keys() != EXITS.keys():
        raise ValueError(f"{profile.name}: incomplete board fixture")
    results = {}
    for case, status in EXITS.items():
        binary = directory / (case + ".elf")
        if digest(binary) != hashes[case]:
            raise ValueError(f"{profile.name}: {binary.name} does not match its build")
        with binary.open("rb") as source:
            elf = ELFFile(source)
            verify_elf_profile(elf, profile, "ET_EXEC")
            loads = [s for s in elf.iter_segments() if s["p_type"] == "PT_LOAD" and s["p_vaddr"] == RAM]
            origin = OTHER_ROM if case.startswith("moved-") else ROM
            if len(loads) != 1 or loads[0]["p_paddr"] != origin or loads[0]["p_filesz"] < 12:
                raise ValueError(f"{profile.name}: {case} has the wrong data load")
        for board in ("malta", "mipssim"):
            boot = ["-kernel", binary] if board == "mipssim" else ["-device", f"loader,file={binary},cpu-num=0"]
            run([engine, "-machine", board, "-cpu", cpu, "-m", "64M", "-nodefaults", "-display", "none",
                 "-monitor", "none", "-serial", "none", "-nic", "none", "-no-reboot", "-semihosting-config",
                 "enable=on,target=native", *boot], expected=status)
        results[case] = {"sha256": hashes[case], "malta": status, "mipssim": status}
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="operation", required=True)
    build = sub.add_parser("build")
    execute = sub.add_parser("execute")
    for command in (build, execute):
        command.add_argument("--root", type=Path, required=True)
        command.add_argument("--gp64-o32", action="store_true",
                             help="Also run the o32 calling convention on MIPS64R2")
    for name in ("clang", "lld", "neverd"):
        build.add_argument("--" + name, required=True, type=lambda s: Path(shutil.which(s) or s).absolute())
    build.add_argument("--lto", choices=("full", "thin"),
                       help="Use Clang bitcode for the selected function and the retained driver archive")
    build.add_argument("--mixed-cpu", action="store_true",
                       help="Link the R1 board driver with an R2 rotate function in the same archive")
    args = parser.parse_args()
    root = args.root.resolve()
    profiles = [Profile(abi, little) for abi in ABIS for little in (False, True)]
    if args.gp64_o32:
        profiles.extend(Profile("o32", little, gp64_o32=True) for little in (False, True))
    manifest = root / "programs.json"
    if args.operation == "build":
        results = {}
        for profile in profiles:
            out = root / profile.name
            out.mkdir(exist_ok=True, parents=True)
            with tempfile.TemporaryDirectory() as tmp:
                results[profile.name] = build_profile(args, profile, Path(tmp), out)
        encode(manifest, results)
    else:
        hashes = json.loads(manifest.read_text())
        if hashes.keys() != {p.name for p in profiles}:
            raise ValueError("The built board profiles differ from the requested ones")
        results = {p.name: execute_profile(p, root / p.name, hashes[p.name]) for p in profiles}
        encode(root / "execution.json", results)


if __name__ == "__main__":
    main()
