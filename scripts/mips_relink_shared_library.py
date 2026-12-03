"""Relink a versioned MIPS DSO and run its original glibc consumer with each product."""

import json
import shutil
import subprocess

from check_mips_elf_relink import MODES, digest, encode, run


def build_shared_library(compiler, linker, cli, work, directory, source, soname, libdir, loader):
    directory.mkdir(parents=True, exist_ok=True)
    for name, delta in (("weight.o", 5), ("weight-new.o", 9)):
        run([*compiler, "-ffunction-sections", f"-DWEIGHT_DELTA={delta}",
             source, "-o", name], cwd=work)
    for name, version, placement in (
        ("library.ld", "ARITH_1.0", ".weight.base : { *(.text.shared_weight) }"),
        ("separate.ld", "ARITH_1.0", ".weight.update ALIGN(256) : { . += 256; *(.text.shared_weight) }"),
        ("incompatible.ld", "ARITH_2.0", ".weight.update ALIGN(256) : { . += 256; *(.text.shared_weight) }"),
    ):
        (work / name).write_text(f"VERSION {{ {version} {{ global: shared_weight; local: *; }}; }}\n"
                                 f"SECTIONS {{ {placement} }} INSERT AFTER .text;\n", encoding="utf-8")
    deps = ["libc.so.6", loader]
    link = [linker, "-shared", "--soname", soname]
    manifest = dict(shared=True, objects=["weight.o", *deps], original="weight.o",
                    replacement="weight-new.o", function="shared_weight", layout="library.ld",
                    sectionLayout="separate.ld", section=".weight.update", linuxPageSize=4096)
    path = work / "library.json"
    encode(path, manifest)
    original = work / soname
    run([*link, "-T", "library.ld", "-o", original, "weight.o", *deps], cwd=work)
    (work / "consumer.ld").write_text("ENTRY(__start)\n", encoding="utf-8")
    consumer = work / "consumer"
    run([linker, "-pie", "--dynamic-linker", f"/{libdir}/{loader}", "-rpath", f"$ORIGIN:$ORIGIN/../../{libdir}",
         "-T", "consumer.ld", "-o", consumer, "start.o", "app.o", "calc.o", soname, *deps], cwd=work)
    hashes = {"consumer": digest(consumer)}
    for case in ("original", *MODES, "incompatible"):
        dest = directory / case
        dest.mkdir(exist_ok=True)
        target = dest / soname
        shutil.copyfile(consumer, dest / "consumer")
        if case == "original":
            shutil.copyfile(original, target)
        else:
            layout = {"section": "separate.ld", "inplace": "library.ld", "incompatible": "incompatible.ld"}[case]
            direct = work / "reference.so"
            run([*link, "-T", layout, "-o", direct, "weight-new.o", *deps], cwd=work)
            if case == "incompatible":
                # This DSO has the expected function name and SONAME, but glibc
                # cannot satisfy the consumer's version requirement with it.
                shutil.copyfile(direct, target)
                previous = directory / "section" / soname
                encode(path, {**manifest, "sectionLayout": layout})
                run([cli, "patch", original, f"--relink={path}", "--mode=section",
                     f"--linker-path={linker}", "-o", previous], cwd=work,
                    error="shared library exports or symbol versions")
                if digest(previous) != hashes["section"]:
                    raise ValueError("an incompatible version replaced the published library")
            else:
                run([cli, "patch", original, f"--relink={path}", f"--mode={case}",
                     f"--linker-path={linker}", "-o", target], cwd=work)
                if digest(target) != digest(direct):
                    raise ValueError(f"{case} library differs from its direct link")
        hashes[case] = digest(target)
    encode(directory / "hashes.json", hashes)


def execute_shared_library(qemu, cpu, root, soname, loader):
    from elftools.elf.elffile import ELFFile

    directory = root / "library"
    hashes = json.loads((directory / "hashes.json").read_text(encoding="utf-8"))
    results = {}
    for mode in ("original", *MODES, "incompatible"):
        case = directory / mode
        library, consumer = case / soname, case / "consumer"
        if digest(library) != hashes[mode] or digest(consumer) != hashes["consumer"]:
            raise ValueError(f"{case} differs from the build host")
        consumer.chmod(consumer.stat().st_mode | 0o111)
        with consumer.open("rb") as f:
            needs = ELFFile(f).get_section_by_name(".gnu.version_r")
            required = {v.name: [a.name for a in aux] for v, aux in needs.iter_versions()}
            if required.get(soname) != ["ARITH_1.0"]:
                raise ValueError(f"{consumer} has no matching ABI requirement")
        with library.open("rb") as f:
            image = ELFFile(f)
            dynamic, = image.iter_segments(type="PT_DYNAMIC")
            exported, = image.get_section_by_name(".dynsym").get_symbol_by_name("shared_weight")
            definitions = image.get_section_by_name(".gnu.version_d")
            versions = {a.name for _, aux in definitions.iter_versions() for a in aux}
            expected_version = "ARITH_2.0" if mode == "incompatible" else "ARITH_1.0"
            section = ".weight.update" if mode in ("section", "incompatible") else ".weight.base"
            if (image["e_type"] != "ET_DYN" or image["e_entry"] or list(image.iter_segments(type="PT_INTERP"))
                    or next(dynamic.iter_tags("DT_SONAME")).soname != soname
                    or [d.needed for d in dynamic.iter_tags("DT_NEEDED")] != ["libc.so.6", loader]
                    or expected_version not in versions or image.get_section(exported["st_shndx"]).name != section):
                raise ValueError(f"{library} has an unexpected runtime interface")
        for binding, policy in (("lazy", ["-U", "LD_BIND_NOW"]), ("now", ["-E", "LD_BIND_NOW=1"])):
            result = subprocess.run([qemu, "-cpu", cpu, "-L", root, *policy, consumer, "MIPS"],
                                    capture_output=True, timeout=60)
            if mode == "incompatible":
                valid = result.returncode != 0 and not result.stdout and b"ARITH_1.0" in result.stderr
            else:
                valid = (result.returncode == (28 if mode == "original" else 32)
                         and result.stdout == b"MIPS dynamic runtime\n" and not result.stderr)
            if not valid:
                raise ValueError(f"{case}/{binding}: {result.returncode}, {result.stdout!r}, {result.stderr!r}")
            results[f"library/{mode}/{binding}"] = result.returncode
    return results
