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
    cc = [args.clang, "--target=" + triple, "-march=" + profile.cpu, "-mabi=" + abi, "-mno-abicalls",
          "-fno-pic", "-ffreestanding", "-fno-stack-protector", "-G0", "-O2", "-c"]
    run([*cc, SOURCES / "startup.S", "-o", "startup.o"], cwd=work)
    for name, delta, address in (("calc.o", 73, ROM), ("updated.o", 105, ROM), ("moved.o", 105, OTHER_ROM)):
        run([*cc, f"-DDELTA={delta}", f"-DROM_ORIGIN={address:#x}", SOURCES / "calc.c", "-o", name], cwd=work)
    template = (SOURCES / "layout.ld.in").read_text()
    base = template.replace("ORIGINAL_CALC", "*(.text.calc)").replace("REPLACEMENT_SECTION", "")
    section = template.replace("ORIGINAL_CALC", "").replace(
        "REPLACEMENT_SECTION", ".calc.update ALIGN(256) : { *(.text.calc) } :code")
    (work / "base.ld").write_text(base)
    (work / "section.ld").write_text(section)
    manifest = dict(objects=["startup.o", "driver.o", "calc.o"], original="calc.o", replacement="updated.o",
                    function="calc", layout="base.ld", sectionLayout="section.ld", section=".calc.update")

    def link(script, obj, output):
        run([args.lld, "-static", "-T", script, "-o", output, "startup.o", "driver.o", obj], cwd=work)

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
    # Keep the copy-enabled driver.o for the physical-address checks below.
    for copy, prefix in ((0, "skip-"), (1, "")):
        run([*cc, f"-DCOPY_DATA={copy}", SOURCES / "driver.c", "-o", "driver.o"], cwd=work)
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
    return {case: digest(out / (case + ".elf")) for case in EXITS}


def execute_profile(profile, directory, hashes):
    from elftools.elf.elffile import ELFFile

    engine = "qemu-system-mips" + ("" if profile.abi == "o32" else "64") + ("el" if profile.little else "")
    cpu = "24Kf" if profile.abi == "o32" else "MIPS64R2-generic"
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
    for name in ("clang", "lld", "neverd"):
        build.add_argument("--" + name, required=True, type=lambda s: Path(shutil.which(s) or s).absolute())
    args = parser.parse_args()
    root = args.root.resolve()
    profiles = [Profile(abi, little) for abi in ABIS for little in (False, True)]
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
        results = {p.name: execute_profile(p, root / p.name, hashes[p.name]) for p in profiles}
        encode(root / "execution.json", results)


if __name__ == "__main__":
    main()
