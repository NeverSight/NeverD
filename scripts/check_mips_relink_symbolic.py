"""Verify MIPS shared-library symbol binding and version defaults from retained link inputs."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

from check_mips_elf_relink import MODES, c_target_flags, digest, run, tools_in
from check_mips_relink_dynamic import SOURCES, dynamic_profiles, glibc_cpu, glibc_loader


def patch_command(cli, work, old, new):
    return [cli, "patch", work / "original.so", "--relink=build.json",
            f"--original-linker-path={old.lld}", f"--linker-path={new.lld}", "-o", work / "updated.so"]


def check(profile, original_tools, update_tools, cli, work):
    compiler = [original_tools.clang, *c_target_flags(profile), "-ffunction-sections"]
    run([*compiler, "-c", SOURCES / "symbolic.c", "-o", "bindings.o"], cwd=work)
    for tools, delta, obj in ((original_tools, 5, "calc.o"), (update_tools, 9, "new.o")):
        run([tools.clang, *compiler[1:], f"-DDELTA={delta}", "-c", SOURCES / "calc.c", "-o", obj], cwd=work)
    for name, section, location in (("base.ld", ".calc.base", "AFTER"), ("moved.ld", ".calc.update", "BEFORE")):
        (work / name).write_text(f"SECTIONS {{ {section} : {{ *(.text.calc) }} }} INSERT {location} .text;\n")

    manifest = dict(shared=True, objects=["bindings.o", "calc.o"], original="calc.o", replacement="new.o",
                    function="calc", layout="base.ld", sectionLayout="moved.ld", section=".calc.update")
    original, target = work / "original.so", work / "updated.so"
    manifest_path = work / "build.json"
    patch = patch_command(cli, work, original_tools, update_tools)
    hashes = set()
    for policy in ("default", "all", "functions", "non-weak", "non-weak-functions"):
        options = ["-shared", "--soname=libfixture.so"]
        settings = manifest.copy()
        if policy == "all":
            options.append("-Bsymbolic")
        elif policy != "default":
            options.append("-Bsymbolic-" + policy)
            settings["symbolicBinding"] = policy
        run([original_tools.lld, *options, "-T", "base.ld", "-o", original, "bindings.o", "calc.o"], cwd=work)
        hashes.add(digest(original))
        manifest_path.write_text(json.dumps(settings))
        for mode in MODES:
            layout = "moved.ld" if mode == "section" else "base.ld"
            reference = work / "reference.so"
            run([update_tools.lld, *options, "-T", layout, "-o", reference, "bindings.o", "new.o"], cwd=work)
            run([*patch, "--mode=" + mode], cwd=work)
            if target.read_bytes() != reference.read_bytes():
                raise ValueError(f"{profile.name} {policy} {mode} differs from the independent link")

    if len(hashes) != 5:
        raise ValueError(f"{profile.name} fixture does not distinguish all five binding policies")
    previous = digest(target)
    for fields, error in (({}, "do not reproduce the input ELF"),
                          ({"symbolicBinding": "unknown"}, "symbolicBinding requires"),
                          ({"shared": False, "symbolicBinding": "functions"}, "symbolicBinding requires")):
        manifest_path.write_text(json.dumps({**manifest, **fields}))
        for mode in MODES:
            run([*patch, "--mode=" + mode], cwd=work, error=error)
            if digest(target) != previous:
                raise ValueError(f"{profile.name} failed {mode} relink replaced the previous output")


def build_version_consumer(profile, old, sysroots, work, *, source="versioned_tls_client.c", libraries=("original.so",)):
    libdir, loader = glibc_loader(profile)
    sysroot = sysroots.resolve() / profile.linux_sysroot
    runtime = work / "guest" / libdir
    runtime.mkdir(parents=True)
    for name in ("libc.so.6", loader):
        shutil.copy2(sysroot / "dynamic" / name, runtime / name)
    interpreter = runtime / loader
    interpreter.chmod(interpreter.stat().st_mode | 0o111)
    for src, obj in (("start.S", "start.o"), ("entry.c", "entry.o"), (source, "client.o")):
        run([old.clang, *c_target_flags(profile), "-isystem", sysroot / "include", "-c", SOURCES / src,
             "-o", obj], cwd=work)
    run([old.lld, "-pie", "--dynamic-linker", f"/{libdir}/{loader}", "-rpath", f"/{libdir}",
         "-e", "__start", "-o", "consumer", "start.o", "entry.o", "client.o", *libraries,
         runtime / "libc.so.6", interpreter], cwd=work)


def run_version_consumer(profile, library, expected, work, *args):
    libdir, _ = glibc_loader(profile)
    root = work / "guest"
    shutil.copyfile(library, root / libdir / "libdual.so.1")
    for binding in (["-U", "LD_BIND_NOW"], ["-E", "LD_BIND_NOW=1"]):
        run([profile.qemu, "-cpu", glibc_cpu(profile), "-L", root, *binding, work / "consumer", *args],
            expected=expected, cwd=work)


def run_export_consumer(profile, library, expected, page, work):
    for byte in ("first", "last"):
        run_version_consumer(profile, library, expected, work, "libdual.so.1", byte, str(page))


def check_versioned_tls_storage(readobj, library, alignment=64):
    output = subprocess.check_output([readobj, "--elf-output-style=JSON", "--dyn-symbols",
                                      "--program-headers", library], text=True, timeout=60)
    elf, = json.loads(output)
    symbols = (row["Symbol"] for row in elf["DynamicSymbols"])
    exports = {s["Name"]["Name"]: s for s in symbols}
    old, default = (exports.get(name) for name in ("scratch@MIPS_1", "scratch@@MIPS_2"))
    for symbol, section, size in ((old, ".tdata", 17), (default, ".tbss", 65)):
        if (symbol is None or symbol["Type"]["Name"] != "TLS" or
                symbol["Section"]["Name"] != section or symbol["Size"] != size):
            raise ValueError(f"{library} lacks the expected {size}-byte TLS export in {section}")
    tls, = (row["ProgramHeader"] for row in elf["ProgramHeaders"]
            if row["ProgramHeader"]["Type"]["Name"] == "PT_TLS")
    if (old["Value"] + old["Size"] > tls["FileSize"] or tls["FileSize"] > default["Value"] or
            default["Value"] + default["Size"] > tls["MemSize"] or
            tls["Alignment"] < alignment or default["Value"] % alignment or
            (tls["VirtualAddress"] + default["Value"]) % alignment):
        raise ValueError(f"{library} does not place the aligned default export in zero-filled TLS")


def check_default_versions(profile, old, new, cli, work, sysroots=None):
    # Each alternative keeps the public names and both version definitions.
    for obj, tools, flags in (("base.o", old, ["-DDELTA=5"]), ("update.o", new, ["-DDELTA=9"]),
                              ("function.o", new, ["-DDELTA=9", "-DSWAP_FUNCTION"]),
                              ("data.o", new, ["-DDELTA=9", "-DSWAP_DATA"]),
                              ("data-align.o", new, ["-DDELTA=9", "-DPAYLOAD_ALIGNMENT=4"]),
                              ("data-decl.o", new, ["-DDELTA=9", "-DPAYLOAD_ALIGNMENT=4",
                                                    "-DPAYLOAD_PREFIX_SIZE=64"]),
                              ("data-ro.o", new, ["-DDELTA=9", "-DREADONLY_PAYLOAD"]),
                              ("data-relro.o", new, ["-DDELTA=9", "-DRELRO_PAYLOAD"]),
                              ("tls.o", new, ["-DDELTA=9", "-DSWAP_TLS"]),
                              ("tls-size.o", new, ["-DDELTA=9", "-DGROW_TLS"]),
                              ("tls-align.o", new, ["-DDELTA=9", "-DSCRATCH_ALIGNMENT=1"]),
                              ("tls-offset.o", new, ["-DDELTA=9", "-DSCRATCH_ALIGNMENT=1", "-DSHIFT_SCRATCH"]),
                              ("tls-strong.o", new, ["-DDELTA=9", "-DSCRATCH_ALIGNMENT=128"])):
        run([tools.clang, *c_target_flags(profile), "-ffunction-sections", *flags,
             "-c", SOURCES / "versioned.c", "-o", obj], cwd=work)
    versions = "VERSION { MIPS_1 { }; MIPS_2 { global: hook; bias; counter; scratch; payload; calc; local: *; } MIPS_1; }\n"
    data_layout = "SECTIONS { .api ALIGN(64) : { *(.public.prefix) *(.public.value) } } INSERT AFTER .data;\n"
    for name, placement in (("base.ld", ".calc.base"), ("moved.ld", ".calc.update ALIGN(4096) + 16384")):
        (work / name).write_text(versions + f"SECTIONS {{ {placement} : {{ *(.text.calc) }} }} INSERT AFTER .text;\n" +
                                 data_layout)
    options = ["-shared", "--soname=libdual.so.1"]
    run([old.lld, *options, "-T", "base.ld", "-o", "original.so", "base.o"], cwd=work)
    check_versioned_tls_storage(new.readobj, work / "original.so")
    if sysroots:
        build_version_consumer(profile, old, sysroots, work)
        run_version_consumer(profile, work / "original.so", 6, work)
    manifest = dict(shared=True, objects=["base.o"], original="base.o", function="calc",
                    layout="base.ld", sectionLayout="moved.ld", section=".calc.update")
    patch = patch_command(cli, work, old, new)
    target = work / "updated.so"
    for mode in MODES:
        layout = "moved.ld" if mode == "section" else "base.ld"
        run([new.lld, *options, "-T", layout, "-o", "reference.so", "update.o"], cwd=work)
        for obj in ("update.o", "function.o", "data.o", "data-align.o", "data-decl.o",
                    "data-ro.o", "data-relro.o", "tls.o", "tls-size.o", "tls-align.o", "tls-offset.o"):
            (work / "build.json").write_text(json.dumps({**manifest, "replacement": obj}))
            if obj == "update.o":
                error = None
            elif obj in ("data-align.o", "data-decl.o"):
                error = "relink reduced data alignment for payload@@MIPS_2"
            elif obj in ("data-ro.o", "data-relro.o"):
                error = "relink removed write access for payload@@MIPS_2"
            elif obj in ("tls-align.o", "tls-offset.o"):
                error = "relink reduced TLS alignment for scratch@@MIPS_2"
            else:
                error = "relink changed shared library exports or symbol versions"
            run([*patch, "--mode=" + mode], cwd=work, error=error)
            if target.read_bytes() != (work / "reference.so").read_bytes():
                raise ValueError(f"{profile.name} {mode} {obj} did not retain the version-compatible output")
        check_versioned_tls_storage(new.readobj, target)
        if sysroots:
            run_version_consumer(profile, target, 10, work)
    (work / "build.json").write_text(json.dumps({**manifest, "replacement": "tls-strong.o"}))
    reference = work / "strong.so"
    run([new.lld, *options, "-T", "moved.ld", "-o", reference, "tls-strong.o"], cwd=work)
    run([*patch, "--mode=section"], cwd=work)
    if target.read_bytes() != reference.read_bytes():
        raise ValueError(f"{profile.name} stronger TLS alignment differs from the independent link")
    check_versioned_tls_storage(new.readobj, target, 128)
    if sysroots:
        run_version_consumer(profile, target, 10, work)

    # A skewed template can preserve the address alignment at startup while
    # changing the symbol offset used by a consumer that first opens the DSO.
    (work / "skew.ld").write_text((work / "moved.ld").read_text() +
                                  "OVERWRITE_SECTIONS { .tdata ALIGN(65536) + 4 : { *(.tdata*) } }\n")
    (work / "build.json").write_text(json.dumps({**manifest, "replacement": "update.o", "sectionLayout": "skew.ld"}))
    run([*patch, "--mode=section"], cwd=work, error="relink reduced TLS alignment for scratch@@MIPS_2")
    if target.read_bytes() != reference.read_bytes():
        raise ValueError(f"{profile.name} skewed TLS update replaced the previous library")


def payload_layout(reader, library):
    args = [reader, "--elf-output-style=JSON", "--dyn-symbols", "--program-headers", library]
    elf, = json.loads(subprocess.check_output(args, text=True, timeout=60))
    symbol, = (row["Symbol"] for row in elf["DynamicSymbols"]
               if row["Symbol"]["Name"]["Name"] == "payload@@MIPS_1")
    return symbol, [row["ProgramHeader"] for row in elf["ProgramHeaders"]]


def payload_and_relro(reader, library):
    symbol, headers = payload_layout(reader, library)
    relro, = (p for p in headers if p["Type"]["Name"] == "PT_GNU_RELRO")
    return (symbol["Value"], symbol["Size"], relro["VirtualAddress"], relro["MemSize"])


def protected_payload_bytes(reader, library, page_size=4096):
    value, size, start, length = payload_and_relro(reader, library)
    end = value + size
    if size != 65 or value % 64 or end > start:
        raise ValueError(f"{library} does not place the aligned payload before GNU RELRO")
    first = start & -page_size
    last = (start + length) & -page_size
    return max(0, min(end, last) - max(value, first))


def check_export_read_access(profile, old, new, cli, work, sysroots, *, original_section="mapped"):
    def check_mapping(library, section):
        symbol, headers = payload_layout(new.readobj, library)
        start, size = symbol["Value"], symbol["Size"]
        flags = [p["Flags"]["Value"] for p in headers if p["Type"]["Name"] == "PT_LOAD" and
                 p["VirtualAddress"] <= start and start + size <= p["VirtualAddress"] + p["MemSize"]]
        relro, = (p for p in headers if p["Type"]["Name"] == "PT_GNU_RELRO")
        begin = relro["VirtualAddress"]
        end = (begin + relro["MemSize"]) & -4096
        covered = (begin & -4096) <= start and start + size <= end
        expected_flags = {"mapped": [4], "covered": [0], "reserved": [0], "file": []}
        if size != 128 or flags != expected_flags[section] or covered != (section == "covered"):
            raise ValueError(f"{library} has unexpected load or RELRO coverage for {section}")
        if section == "covered" and start + size > begin:
            raise ValueError(f"{library} must rely on rounding down the start of RELRO")

    work.mkdir()
    layout = (SOURCES / "export_read.ld.in").read_text()
    for name, section, gap in (("base.ld", ".calc.base", "0"),
                               ("moved.ld", ".calc.update ALIGN(4096) + 16384", "65536")):
        (work / name).write_text(layout.replace("CALC_SECTION", section).replace("DATA_GAP", gap))
    replacements = [("update.o", original_section)]
    if original_section == "covered":
        replacements.append(("mapped.o", "mapped"))
    replacements.extend([("reserved.o", "reserved"), ("file.o", "file")])
    for obj, section in [("base.o", original_section), *replacements]:
        tool, delta = (old, 5) if obj == "base.o" else (new, 9)
        run([tool.clang, *c_target_flags(profile), "-ffunction-sections", f"-DDELTA={delta}",
             f'-DEXPORT_SECTION=".fixture.{section}"', "-c", SOURCES / "export_halves.c", "-o", obj], cwd=work)
    options = ["-shared", "--soname=libdual.so.1", "-T"]
    original, output, reference = (work / name for name in ("original.so", "updated.so", "reference.so"))
    run([old.lld, *options, "base.ld", "base.o", "-o", original], cwd=work)
    check_mapping(original, original_section)
    if sysroots:
        build_version_consumer(profile, old, sysroots, work, source="export_read_client.c")
        run_version_consumer(profile, original, 6, work)
    manifest = dict(shared=True, objects=["base.o"], original="base.o", function="calc", section=".calc.update",
                    layout="base.ld", sectionLayout="moved.ld", linuxPageSize=4096)
    for mode, script in (("section", "moved.ld"), ("inplace", "base.ld")):
        for obj, section in replacements:
            run([new.lld, *options, script, obj, "-o", reference], cwd=work)
            check_mapping(reference, section)
            (work / "build.json").write_text(json.dumps({**manifest, "replacement": obj}))
            error = None
            if section in ("reserved", "file"):
                error = "relink removed read access for payload@@MIPS_1"
            elif mode == "inplace" and section != original_section:
                error = "inplace relink changed the entry or load layout"
            expected = output.read_bytes() if error else reference.read_bytes()
            run([*patch_command(cli, work, old, new), "--mode=" + mode], cwd=work, error=error)
            if output.read_bytes() != expected:
                raise ValueError(f"{profile.name} {mode} published the wrong read-only data")
            if sysroots:
                run_version_consumer(profile, output, 10, work)


def check_export_write_offsets(profile, old, new, cli, work, runtime_page):
    # The retained consumer probes offsets 0 and 64 in separate processes.
    # A successful write to either half returns calc(1).
    def observe(library, side, success):
        if runtime_page == 4096:
            for byte, status in (("first", success if side == "left" else 81),
                                 ("last", 81 if side == "left" else success)):
                run_version_consumer(profile, library, status, work, "libdual.so.1", byte, "4096")

    def check_half(library, side):
        value, size, start, length = payload_and_relro(new.readobj, library)
        first = max(value, start & -4096) - value
        last = min(value + size, (start + length) & -4096) - value
        protected = (64, 128) if side == "left" else (0, 64)
        if size != 128 or value % 64 or (first, last) != protected:
            raise ValueError(f"{profile.name} unexpected protected half in {library}")

    directory = work / "export-halves"
    directory.mkdir()
    layout = (SOURCES / "export_halves.ld.in").read_text()
    for name, section in (("base.ld", ".calc.base"), ("moved.ld", ".calc.update ALIGN(4096) + 16384")):
        (directory / name).write_text(layout.replace("CALC_SECTION", section))
    for side in ("left", "right"):
        for suite, role, delta in ((old, "old", 5), (new, "new", 9)):
            run([suite.clang, *c_target_flags(profile), "-ffunction-sections", f"-DDELTA={delta}",
                 f'-DEXPORT_SECTION=".fixture.{side}"', "-c", SOURCES / "export_halves.c",
                 "-o", f"{role}-{side}.o"], cwd=directory)
    options = ["-shared", "--soname=libdual.so.1", "-T"]
    original = directory / "original.so"
    output = directory / "updated.so"
    direct = directory / "reference.so"
    for side, opposite in (("left", "right"), ("right", "left")):
        obj = f"old-{side}.o"
        run([old.lld, *options, "base.ld", obj, "-o", original], cwd=directory)
        check_half(original, side)
        observe(original, side, 6)
        manifest = dict(shared=True, objects=[obj], original=obj, function="calc", layout="base.ld",
                        sectionLayout="moved.ld", section=".calc.update", linuxPageSize=4096)
        for mode, script in (("section", "moved.ld"), ("inplace", "base.ld")):
            for updated in (side, opposite):
                replacement = f"new-{updated}.o"
                run([new.lld, *options, script, replacement, "-o", direct], cwd=directory)
                check_half(direct, updated)
                (directory / "build.json").write_text(json.dumps({**manifest, "replacement": replacement}))
                stable = updated == side
                expected = direct.read_bytes() if stable else output.read_bytes()
                error = None if stable else "relink removed write access for payload@@MIPS_1"
                run([*patch_command(cli, directory, old, new), "--mode=" + mode], cwd=directory, error=error)
                if output.read_bytes() != expected:
                    raise ValueError(f"{profile.name} {mode} published the wrong writable half")
                observe(output, side, 10)
                if not stable:
                    observe(direct, opposite, 10)


def check_export_write_pages(profile, old, new, cli, work, sysroots=None):
    work.mkdir()
    layout = (SOURCES / "export_pages.ld.in").read_text()
    for name, section in (("base.ld", ".calc.base"), ("moved.ld", ".calc.update ALIGN(4096) + 16384")):
        (work / name).write_text(layout.replace("CALC_SECTION", section))
    # The protected suffix of the object has length 0, 1 or 65 bytes.
    variants = (("writable", 4032, 4160, 0), ("partial", 4032, 32, 1), ("readonly", 64, 32, 65))
    for name, prefix, gap, _ in variants:
        for tools, delta, suffix in ((old, 5, "base"), (new, 9, "update")):
            run([tools.clang, *c_target_flags(profile), "-ffunction-sections", f"-DPREFIX_SIZE={prefix}",
                 f"-DGAP_SIZE={gap}", f"-DDELTA={delta}", "-c", SOURCES / "export_pages.c",
                 "-o", f"{name}-{suffix}.o"], cwd=work)
    options = ["-shared", "--soname=libdual.so.1", "-T"]
    output = work / "updated.so"
    reference = work / "reference.so"
    manifest = dict(shared=True, function="calc", layout="base.ld", sectionLayout="moved.ld",
                    section=".calc.update", linuxPageSize=4096)
    for index, (name, _, _, previous) in enumerate(variants):
        original = name + "-base.o"
        run([old.lld, *options, "base.ld", "-o", "original.so", original], cwd=work)
        if protected_payload_bytes(new.readobj, work / "original.so") != previous:
            raise ValueError(f"{profile.name} unexpected original protection for {name}")
        for mode in MODES:
            script = "moved.ld" if mode == "section" else "base.ld"
            # First establish a compatible output, then try losing writes at each boundary.
            for replacement, _, _, protected in variants[index:]:
                obj = replacement + "-update.o"
                run([new.lld, *options, script, "-o", reference, obj], cwd=work)
                if protected_payload_bytes(new.readobj, reference) != protected:
                    raise ValueError(f"{profile.name} unexpected updated protection for {replacement}")
                (work / "build.json").write_text(json.dumps({**manifest, "objects": [original],
                                                             "original": original, "replacement": obj}))
                expected = reference.read_bytes() if previous == protected else output.read_bytes()
                error = None if previous == protected else "relink removed write access for payload@@MIPS_1"
                run([*patch_command(cli, work, old, new), "--mode=" + mode], cwd=work, error=error)
                if output.read_bytes() != expected:
                    raise ValueError(f"{profile.name} {mode} produced the wrong file for {name} to {replacement}")

    # Use the same ELF at every deployment page size. Extending the gap
    # makes the next RELRO boundary cover payload only on 16 KiB kernels.
    run([new.clang, *c_target_flags(profile), "-ffunction-sections", "-DPREFIX_SIZE=4032",
         "-DGAP_SIZE=11264", "-DDELTA=9", "-c", SOURCES / "export_pages.c", "-o", "middle.o"], cwd=work)
    original = "writable-base.o"
    run([old.lld, *options, "base.ld", "-o", "original.so", original], cwd=work)
    if protected_payload_bytes(new.readobj, work / "original.so", 16384) != 0:
        raise ValueError(f"{profile.name} original payload is not writable on a 16 KiB page")
    pages = (4096, 8192, 16384, 32768, 65536)
    runtime_page = None
    if sysroots:
        build_version_consumer(profile, old, sysroots, work, source="export_pages_client.c", libraries=())
        runtime_page = int(subprocess.check_output([profile.qemu, "-cpu", glibc_cpu(profile), "-L", work / "guest",
                                                    work / "consumer"], text=True, cwd=work, timeout=60))
        if runtime_page not in pages:
            raise ValueError(f"{profile.name} unexpected guest page size {runtime_page}")
        run_export_consumer(profile, work / "original.so", 6, runtime_page, work)
    for mode, script, obj in (("section", "moved.ld", "middle.o"),
                              ("inplace", "base.ld", "writable-update.o")):
        run([new.lld, *options, script, "-o", reference, obj], cwd=work)
        if protected_payload_bytes(new.readobj, reference, 16384) != (65 if mode == "section" else 0):
            raise ValueError(f"{profile.name} unexpected 16 KiB RELRO coverage for {mode}")
        linked = reference.read_bytes()
        for page in pages:
            (work / "build.json").write_text(json.dumps({**manifest, "objects": [original], "original": original,
                                                         "replacement": obj, "linuxPageSize": page}))
            loses_writes = mode == "section" and page == 16384
            if loses_writes:
                shutil.copyfile(work / "original.so", output)
            expected = output.read_bytes() if loses_writes else linked
            error = "relink removed write access for payload@@MIPS_1" if loses_writes else None
            run([*patch_command(cli, work, old, new), "--mode=" + mode], cwd=work, error=error)
            if output.read_bytes() != expected:
                raise ValueError(f"{profile.name} {mode} produced the wrong file for page size {page}")
            if page == runtime_page:
                run_export_consumer(profile, output, 6 if loses_writes else 10, page, work)
                if loses_writes:
                    run_export_consumer(profile, reference, 81, page, work)

    check_export_write_offsets(profile, old, new, cli, work, runtime_page)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", required=True, type=Path)
    parser.add_argument("--tools", required=True, type=Path)
    parser.add_argument("--original-tools", type=Path)
    parser.add_argument("--execute-with-sysroots", type=Path, metavar="DIR",
                        help="run the versioned TLS and exported-data consumers under Linux-user QEMU with these glibc sysroots")
    args = parser.parse_args()
    old = tools_in((args.original_tools or args.tools).resolve())
    new = tools_in(args.tools.resolve())
    for name, profile in dynamic_profiles((2,)):
        if profile.isa == "classic":
            with tempfile.TemporaryDirectory(prefix=name + "-binding-") as temp:
                check(profile, old, new, args.neverd.resolve(), Path(temp))
                check_default_versions(profile, old, new, args.neverd.resolve(), Path(temp), args.execute_with_sysroots)
                check_export_write_pages(profile, old, new, args.neverd.resolve(), Path(temp) / "write-pages",
                                         args.execute_with_sysroots)
                check_export_read_access(profile, old, new, args.neverd.resolve(), Path(temp) / "read-access",
                                         args.execute_with_sysroots)
                check_export_read_access(profile, old, new, args.neverd.resolve(), Path(temp) / "relro-read",
                                         args.execute_with_sysroots, original_section="covered")
            print(f"{name}: shared-library binding, versions, data access and TLS checks passed")


if __name__ == "__main__":
    main()
