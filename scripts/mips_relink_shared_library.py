"""Relink a versioned MIPS DSO and run its original glibc consumer with each product."""

import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile

from check_mips_elf_relink import MODES, check_linux_page_updates, checked_mips_symbol, digest, encode, run


TLS_PROVIDER = "libstate.so.1"
SECOND_WEIGHT_DELTA = 17


def weight_deltas(isa):
    # The microMIPS instruction for +5 is shorter than the one for +9.
    return (9, 13) if isa == "micromips" else (5, 9)


def check_original_mips16_linker(cli, work, original, manifest, link):
    """Try the newer compiler's TLS objects with the linker that built the original DSO."""
    path = work / "original-linker.json"
    reference = work / "original-linker-reference.so"
    target = work / "original-linker-update.so"
    deps = manifest["objects"][1:]
    patch = [cli, "patch", original, f"--relink={path}", f"--linker-path={link[0]}", "-o", target]

    encode(path, {**manifest, "replacement": "weight-new-ie.o"})
    for mode in MODES:
        layout = manifest["sectionLayout" if mode == "section" else "layout"]
        run([*link, "-T", layout, "-o", reference, "weight-new-ie.o", *deps], cwd=work)
        run([*patch, f"--mode={mode}"], cwd=work)
        if digest(target) != digest(reference):
            raise ValueError(f"{mode} initial-exec update differs from the original linker")

    encode(path, manifest)
    probe = subprocess.run([*link, "-T", manifest["sectionLayout"], "-o", reference,
                            manifest["replacement"], *deps], cwd=work, capture_output=True, text=True, timeout=60)
    if probe.returncode == 0:
        run([*patch, "--mode=section"], cwd=work)
        if digest(target) != digest(reference):
            raise ValueError("dynamic TLS update differs from the original linker")
        return

    # MIPS16 TLS GD, LDM, DTPREL_HI16 and DTPREL_LO16 in the same valid object.
    missing = {"106", "107", "108", "109"}
    diagnostic = r"unknown relocation \((\d+)\)"
    if set(re.findall(diagnostic, probe.stderr)) != missing:
        raise ValueError(f"unexpected original linker error: {probe.stderr}")
    previous = digest(target)
    for mode in MODES:
        result = subprocess.run([*patch, f"--mode={mode}"], cwd=work, capture_output=True, text=True, timeout=60)
        if result.returncode == 0 or set(re.findall(diagnostic, result.stderr)) != missing:
            raise ValueError(f"{mode} did not report the original linker's missing TLS relocations: {result.stderr}")
        if digest(target) != previous:
            raise ValueError(f"{mode} replaced the previous initial-exec library after the linker failed")


def build_shared_library(compiler, linker, cli, work, directory, source, soname, libdir, loader,
                         *, weight_compiler, isa, include_dir, gc_sections=False, emit_relocs=False,
                         update_tools=None):
    directory.mkdir(parents=True, exist_ok=True)
    run([*compiler, source.with_name("tls_state.c"), "-o", "state.o"], cwd=work)
    (work / "state.ld").write_text("VERSION { STATE_1.0 { global: other_counter; other_fixed; local: *; }; }\n",
                                   encoding="utf-8")
    run([linker, "-shared", "--soname", TLS_PROVIDER, "-T", "state.ld",
         "-o", TLS_PROVIDER, "state.o"], cwd=work)
    run([*compiler, "-isystem", include_dir, "-DWITH_IMPORTED_TLS",
         source.with_name("app.c"), "-o", "threaded.o"], cwd=work)
    original_delta, updated_delta = weight_deltas(isa)
    migrate_tls = isa == "mips16" and update_tools is not None
    if migrate_tls:
        # The r25 MIPS16 compiler supports initial-exec. Give the exported
        # entry a fixed-size call to a helper whose TLS sequence can change.
        weight_compiler = [*weight_compiler, "-DSEPARATE_TLS_ENTRY"]
    updated_compiler = [update_tools.clang, *weight_compiler[1:]] if update_tools else weight_compiler
    initial_exec = ["-ftls-model=initial-exec"] if migrate_tls else []
    weights = [("weight.o", original_delta, [*weight_compiler, *initial_exec]),
               ("weight-new.o", updated_delta, updated_compiler)]
    if update_tools:
        weights.append(("weight-next.o", SECOND_WEIGHT_DELTA, updated_compiler))
    if migrate_tls:
        weights.extend([("weight-new-ie.o", updated_delta, [*updated_compiler, *initial_exec]),
                        ("weight-next-ie.o", SECOND_WEIGHT_DELTA, [*updated_compiler, *initial_exec])])
    for name, delta, compile_args in weights:
        run([*compile_args, "-ffunction-sections", "-DWITH_IMPORTED_TLS", f"-DWEIGHT_DELTA={delta}",
             source, "-o", name], cwd=work)
    # Garbage collection can remove .text once its only function moves. The TLS
    # relocations end the read-only load before the DSO's executable segment.
    if gc_sections:
        anchor = ".rel.dyn"
        # LLD places the new executable segment. Aligning the symbol inside it
        # keeps the ELF headers on a separate read-only page.
        moved = ".weight.update : { . = ALIGN(256); . += 256; *(.text.shared_weight) }"
    else:
        anchor = ".text"
        moved = ".weight.update ALIGN(256) : { . += 256; *(.text.shared_weight) }"
    for name, version, placement in (
        ("library.ld", "ARITH_1.0", ".weight.base : { *(.text.shared_weight) }"),
        ("separate.ld", "ARITH_1.0", moved),
        ("incompatible.ld", "ARITH_2.0", moved),
    ):
        (work / name).write_text(f"VERSION {{ {version} {{ global: shared_weight; published; local: *; }}; }}\n"
                                 f"SECTIONS {{ {placement} }} INSERT AFTER {anchor};\n", encoding="utf-8")
    deps = [TLS_PROVIDER, "libc.so.6", loader]
    link = [linker, "-shared", "--soname", soname, "-rpath", "$ORIGIN"]
    if gc_sections:
        deps.append("unused.o")
        link.append("--gc-sections")
    manifest = dict(shared=True, objects=["weight.o", *deps], original="weight.o",
                    replacement="weight-new.o", function="shared_weight", layout="library.ld",
                    sectionLayout="separate.ld", section=".weight.update", linuxPageSize=4096, gcSections=gc_sections)
    if emit_relocs:
        link.append("--emit-relocs")
        manifest["emitRelocs"] = True
    path = work / "library.json"
    original = work / soname
    run([*link, "-T", "library.ld", "-o", original, "weight.o", *deps], cwd=work)
    update_link = [update_tools.lld, *link[1:]] if update_tools else link
    original_driver = [f"--original-linker-path={linker}"] if update_tools else []
    (work / "consumer.ld").write_text("ENTRY(__start)\n", encoding="utf-8")
    consumer = work / "consumer"
    run([linker, "-pie", "--dynamic-linker", f"/{libdir}/{loader}", "-rpath", f"$ORIGIN:$ORIGIN/../../{libdir}",
         "-T", "consumer.ld", "-o", consumer, "start.o", "entry.o", "threaded.o", "calc.o", soname, "libc.so.6", loader], cwd=work)
    hashes = {"consumer": digest(consumer), "provider": digest(work / TLS_PROVIDER)}
    for name in ("dlopen", "reload"):
        target = directory / (name + "-consumer")
        run([*compiler, "-isystem", include_dir, source.with_name(name + ".c"), "-o", name + ".o"], cwd=work)
        run([linker, "-e", "__start", "--dynamic-linker", f"/{libdir}/{loader}", "-rpath", f"$ORIGIN/../{libdir}",
             "-o", target, "start.o", "entry.o", name + ".o", "libc.so.6", loader], cwd=work)
        hashes[target.name] = digest(target)
    for case in ("original", *MODES, "incompatible"):
        dest = directory / case
        dest.mkdir(exist_ok=True)
        target = dest / soname
        shutil.copyfile(consumer, dest / "consumer")
        shutil.copyfile(work / TLS_PROVIDER, dest / TLS_PROVIDER)
        if case == "original":
            shutil.copyfile(original, target)
        else:
            layout = {"section": "separate.ld", "inplace": "library.ld", "incompatible": "incompatible.ld"}[case]
            replacement = "weight-new-ie.o" if migrate_tls and case == "inplace" else "weight-new.o"
            direct = work / "reference.so"
            run([*update_link, "-T", layout, "-o", direct, replacement, *deps], cwd=work)
            if case == "incompatible":
                # This DSO has the expected function name and SONAME, but glibc
                # cannot satisfy the consumer's version requirement with it.
                shutil.copyfile(direct, target)
                previous = directory / "section" / soname
                encode(path, {**manifest, "sectionLayout": layout})
                run([cli, "patch", original, f"--relink={path}", "--mode=section",
                     *original_driver, f"--linker-path={update_link[0]}", "-o", previous], cwd=work,
                    error="shared library exports or symbol versions")
                if digest(previous) != hashes["section"]:
                    raise ValueError("an incompatible version replaced the published library")
            else:
                patch = [cli, "patch", original, f"--relink={path}", f"--mode={case}",
                         *original_driver, f"--linker-path={update_link[0]}", "-o", target]
                check_linux_page_updates(patch, path, {**manifest, "replacement": replacement}, target, digest(direct))
        hashes[case] = digest(target)
    if migrate_tls:
        check_original_mips16_linker(cli, work, original, manifest, link)
    if update_tools:
        # The first update is now the input ELF. Replay its object and layout
        # with the current linker before installing the third function body.
        retained = work / "weight-original.o"
        shutil.copyfile(work / manifest["original"], retained)
        for first in MODES:
            previous = "weight-new-ie.o" if migrate_tls and first == "inplace" else "weight-new.o"
            shutil.copyfile(work / previous, work / "weight.o")
            if first == "section":
                current, moved, section = "separate.ld", "library.ld", ".weight.base"
            else:
                current, moved, section = "library.ld", "separate.ld", ".weight.update"
            # Restore the retained object with the linker that produced it.
            # The currently installed library must first reproduce with the newer linker.
            restored = directory / f"restored-{first}.so"
            shutil.copyfile(directory / first / soname, restored)
            encode(path, {**manifest, "layout": current, "sectionLayout": manifest["layout"],
                          "section": ".weight.base", "replacement": retained.name})
            run([cli, "patch", restored, f"--relink={path}", f"--mode={first}",
                 f"--original-linker-path={update_tools.lld}", f"--linker-path={linker}", "-o", restored], cwd=work)
            hashes[restored.name] = digest(restored)
            if hashes[restored.name] != hashes["original"]:
                raise ValueError(f"{first} failed to restore the original library byte for byte")
            for second in MODES:
                replacement = "weight-next-ie.o" if migrate_tls and first == second == "inplace" else "weight-next.o"
                next_manifest = {**manifest, "layout": current, "sectionLayout": moved,
                                 "section": section, "replacement": replacement}
                stage = f"{first}-{second}"
                dest = directory / stage
                dest.mkdir(exist_ok=True)
                for name in ("consumer", TLS_PROVIDER):
                    shutil.copyfile(directory / first / name, dest / name)
                direct = work / "reference.so"
                run([*update_link, "-T", moved if second == "section" else current, "-o", direct,
                     replacement, *deps], cwd=work)
                patch = [cli, "patch", directory / first / soname, f"--relink={path}", f"--mode={second}",
                         f"--linker-path={update_tools.lld}", "-o", dest / soname]
                hashes[stage] = digest(direct)
                check_linux_page_updates(patch, path, next_manifest, dest / soname, hashes[stage])
    if isa == "mips16":
        # Moving the library's accesses from initial-exec to dynamic TLS changes
        # both the generated instructions and the GOT needed by the loader.
        first_delta, _ = weight_deltas(isa)
        run([*weight_compiler, "-ffunction-sections", "-ftls-model=initial-exec", "-DWITH_IMPORTED_TLS",
             f"-DWEIGHT_DELTA={first_delta}", source, "-o", "weight.o"], cwd=work)
        initial_exec = work / "initial-exec.so"
        run([*link, "-T", "library.ld", "-o", initial_exec, "weight.o", *deps], cwd=work)
        migrated = work / "migrated.so"
        patch = [cli, "patch", initial_exec, f"--relink={path}", *original_driver,
                 f"--linker-path={update_link[0]}", "-o", migrated]
        check_linux_page_updates([*patch, "--mode=section"], path, manifest, migrated, hashes["section"])
        run([*patch, "--mode=inplace"], cwd=work, error="inplace function does not fit its original range")
        if digest(migrated) != hashes["section"]:
            raise ValueError("refused MIPS16 TLS model change replaced the previous library")
    encode(directory / "hashes.json", hashes)


def execute_reload(qemu, cpu, root, consumer, original, updated, binding,
                   original_delta, next_delta, expected_hash, *, reject_update=False):
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        active, pending, provider = work / original.name, work / "next.so", work / TLS_PROVIDER
        shutil.copyfile(original, active)
        shutil.copyfile(updated, pending)
        shutil.copyfile(original.with_name(TLS_PROVIDER), provider)
        result = subprocess.run([qemu, "-cpu", cpu, "-L", root, "-U", "LD_BIND_NOW", consumer,
                                 active, pending, provider, binding, str(original_delta),
                                 "missing" if next_delta is None else str(next_delta)],
                                capture_output=True, timeout=60)
        if reject_update:
            code, output = 93, b""
        elif next_delta is None:
            code, output = 72, b"MIPS reload version unavailable\n"
        else:
            code, output = 0, b"MIPS reloaded TLS\n"
        if (result.returncode, result.stdout, result.stderr) != (code, output, b""):
            raise ValueError(f"{updated}/reload/{binding}: {result.returncode}, {result.stdout!r}, {result.stderr!r}")
        if reject_update:
            if digest(active) != digest(original) or digest(pending) != expected_hash:
                raise ValueError(f"{updated}/reload/{binding} altered a library after rejecting it")
        elif pending.exists() or digest(active) != expected_hash:
            raise ValueError(f"{updated}/reload/{binding} did not install the expected image")
        return result.returncode


def retained_code_relocations(image, section):
    tables = [s for s in image.iter_sections() if s["sh_type"] in ("SHT_REL", "SHT_RELA")
              and not s["sh_flags"] & 2 and image.get_section(s["sh_info"]).name == section]
    if len(tables) != 1 or not tables[0].num_relocations() or not image.get_section_by_name(section)["sh_flags"] & 4:
        raise ValueError(f"expected retained relocations for executable section {section}")
    return tables[0]


def check_micro_gp_displacement(image, table, function):
    symbols = image.get_section(table["sh_link"])
    gp, = symbols.get_symbol_by_name("_gp")
    code = image.get_section(table["sh_info"])
    data = code.data()
    parts = []
    for reloc in table.iter_relocations():
        symbol = symbols.get_symbol(reloc["r_info_sym"])
        if symbol.name != function.name:
            continue
        # R_MICROMIPS_GPREL16 / R_MICROMIPS_SUB / R_MICROMIPS_{HI16,LO16}.
        part = reloc["r_info_type3"]
        if (reloc["r_info_type"], reloc["r_info_type2"], reloc["r_info_ssym"]) != (136, 150, 0) or part not in (134, 135):
            raise ValueError(f"unexpected packed relocation on {function.name}")
        address = reloc["r_offset"]
        start = function["st_value"] & ~1
        if not start <= address <= start + function["st_size"] - 4:
            raise ValueError(f"packed relocation outside {function.name}")
        displacement = gp["st_value"] - ((start | 1) + reloc["r_addend"])
        expected = ((displacement + 0x8000) >> 16 if part == 134 else displacement) & 0xffff
        offset = address - code["sh_addr"] + 2
        field = int.from_bytes(data[offset:offset+2], "little" if image.little_endian else "big")
        if field != expected:
            raise ValueError(f"incorrect linked GP displacement in {function.name} at {address:#x}")
        parts.append(part)
    if sorted(parts) != [134, 135]:
        raise ValueError(f"missing retained GP displacement in {function.name}")


def check_mips16_tls_relocations(image, runtime_relocs, initial_exec):
    from elftools.elf.enums import ENUM_RELOC_TYPE_MIPS

    table = retained_code_relocations(image, ".text")
    symbols = image.get_section(table["sh_link"])
    function, _ = checked_mips_symbol(image, symbols, "observe_tls", "mips16")
    gp, = symbols.get_symbol_by_name("_gp")
    text = image.get_section(table["sh_info"])
    code = text.data()
    start = function["st_value"] & ~1
    if function["st_shndx"] != table["sh_info"] or function["st_info"]["type"] != "STT_FUNC":
        raise ValueError("observe_tls is outside the retained MIPS16 code")

    # R_MIPS16_TLS_GD, LDM, DTPREL_HI16, DTPREL_LO16 and GOTTPREL.
    gd, ldm, hi, lo, ie = range(106, 111)
    expected = ({(ie, name) for name in ("adjustment", "published", "other_counter", "other_fixed")}
                if initial_exec else {(gd, "published"), (gd, "other_counter"), (ldm, "adjustment"),
                                      (hi, "adjustment"), (lo, "adjustment"), (ie, "other_fixed")})
    seen = set()
    sites = set()
    for reloc in table.iter_relocations():
        kind = reloc["r_info_type"]
        if not gd <= kind <= 112:  # Includes the two local-exec TLS relocations.
            continue
        symbol = symbols.get_symbol(reloc["r_info_sym"])
        address = reloc["r_offset"]
        offset = address - text["sh_addr"]
        if ((kind, symbol.name) not in expected or symbol["st_info"]["type"] != "STT_TLS"
                or address & 1 or not start <= address <= start + function["st_size"] - 4
                or not 0 <= offset <= len(code) - 4):
            raise ValueError(f"unexpected MIPS16 TLS relocation {kind} for {symbol.name} at {address:#x}")
        if address in sites:
            raise ValueError(f"multiple MIPS16 TLS relocations at {address:#x}")
        sites.add(address)
        prefix, opcode = struct.unpack_from("<HH" if image.little_endian else ">HH", code, offset)
        if prefix >> 11 != 0x1e:
            raise ValueError(f"expected a MIPS16 EXTEND instruction at {address:#x}")
        # EXTEND stores bits 15:11 and 10:5 in its prefix and 4:0 in the next halfword.
        imm = (prefix & 0x1f) << 11 | (prefix & 0x7e0) | (opcode & 0x1f)
        if kind in (hi, lo):
            displacement = symbol["st_value"] - 0x8000  # MIPS dynamic thread pointer bias.
            part = (displacement + 0x8000) >> 16 if kind == hi else displacement
            if imm != (part & 0xffff):
                raise ValueError(f"incorrect MIPS16 TLS displacement for {symbol.name} at {address:#x}")
        else:
            slot = gp["st_value"] + ((imm ^ 0x8000) - 0x8000)
            name = "" if symbol["st_info"]["bind"] == "STB_LOCAL" else symbol.name
            dynamic_kind = "R_MIPS_TLS_TPREL32" if kind == ie else "R_MIPS_TLS_DTPMOD32"
            required = {(slot, ENUM_RELOC_TYPE_MIPS[dynamic_kind], name)}
            if kind == gd:
                required.add((slot + 4, ENUM_RELOC_TYPE_MIPS["R_MIPS_TLS_DTPREL32"], name))
            if not required <= runtime_relocs:
                raise ValueError(f"incorrect MIPS16 TLS GOT slot for {symbol.name} at {address:#x}")
        seen.add((kind, symbol.name))
    if seen != expected:
        raise ValueError("observe_tls is missing a retained MIPS16 TLS reference")


def execute_shared_library(qemu, cpu, root, soname, loader, *, isa="classic", gc_sections=False, emit_relocs=False,
                           second_updates=False):
    from elftools.elf.elffile import ELFFile
    from elftools.elf.enums import ENUM_RELOC_TYPE_MIPS

    directory = root / "library"
    hashes = json.loads((directory / "hashes.json").read_text(encoding="utf-8"))
    results = {}
    late_consumer = directory / "dlopen-consumer"
    reload_consumer = directory / "reload-consumer"
    # Older retained artifact inventories contain only the first consumer.
    has_reload = reload_consumer.name in hashes
    if reload_consumer.exists() != has_reload:
        raise ValueError(f"{reload_consumer} does not match the build inventory")
    if second_updates and not has_reload:
        raise ValueError(f"{directory} needs a reload consumer to verify consecutive updates")
    for executable in ([late_consumer, reload_consumer] if has_reload else [late_consumer]):
        if digest(executable) != hashes[executable.name]:
            raise ValueError(f"{executable} differs from the build host")
        executable.chmod(executable.stat().st_mode | 0o111)
        with executable.open("rb") as f:
            image = ELFFile(f)
            dynamic, = image.iter_segments(type="PT_DYNAMIC")
            stack, = image.iter_segments(type="PT_GNU_STACK")
            if [tag.needed for tag in dynamic.iter_tags("DT_NEEDED")] != ["libc.so.6", loader] or stack["p_flags"] & 1:
                raise ValueError(f"{executable} must start with only glibc and its interpreter")
    original_delta, updated_delta = weight_deltas(isa)
    stages = [("original", ".weight.base", original_delta, "original"),
              ("section", ".weight.update", updated_delta, "original"),
              ("inplace", ".weight.base", updated_delta, "original"),
              ("incompatible", ".weight.update", updated_delta, "original")]
    rollbacks = {}
    if second_updates:
        restored = {mode: directory / f"restored-{mode}.so" for mode in MODES}
        # Older inventories contain only the forward updates.
        if any(path.name in hashes or path.exists() for path in restored.values()):
            for path in restored.values():
                if hashes.get(path.name) != hashes["original"] or digest(path) != hashes["original"]:
                    raise ValueError(f"{path} does not match the original library")
            rollbacks = restored
        for first in MODES:
            for second in MODES:
                # Section updates alternate between the two non-overlapping locations.
                moved = (first == "section") != (second == "section")
                stages.append((f"{first}-{second}", ".weight.update" if moved else ".weight.base",
                               SECOND_WEIGHT_DELTA, first))
    for mode, section, delta, previous in stages:
        case = directory / mode
        library, consumer = case / soname, case / "consumer"
        if (digest(library) != hashes[mode] or digest(consumer) != hashes["consumer"]
                or digest(case / TLS_PROVIDER) != hashes["provider"]):
            raise ValueError(f"{case} differs from the build host")
        consumer.chmod(consumer.stat().st_mode | 0o111)
        with consumer.open("rb") as f:
            needs = ELFFile(f).get_section_by_name(".gnu.version_r")
            required = {v.name: [a.name for a in aux] for v, aux in needs.iter_versions()}
            if required.get(soname) != ["ARITH_1.0"]:
                raise ValueError(f"{consumer} has no matching ABI requirement")
        with library.open("rb") as f:
            image = ELFFile(f)
            if gc_sections and image.get_section_by_name(".relink_unused") is not None:
                raise ValueError(f"{library} retained its unreferenced input section")
            dynamic, = image.iter_segments(type="PT_DYNAMIC")
            symbols = image.get_section_by_name(".dynsym")
            exported, _ = checked_mips_symbol(image, symbols, "shared_weight", isa)
            tls, = symbols.get_symbol_by_name("published")
            needs = image.get_section_by_name(".gnu.version_r")
            requirements = {v.name: [a.name for a in aux] for v, aux in needs.iter_versions()}
            runtime_relocs = {(r["r_offset"], r["r_info_type"], symbols.get_symbol(r["r_info_sym"]).name)
                              for r in image.get_section_by_name(".rel.dyn").iter_relocations()}
            initial_exec = isa == "mips16" and second_updates and mode in ("original", "inplace", "inplace-inplace")
            tls_kinds = ([("TPREL", name) for name in ("", "published", "other_counter", "other_fixed")] if initial_exec
                         else [("DTPMOD", ""), ("DTPMOD", "published"), ("DTPREL", "published"),
                               ("DTPMOD", "other_counter"), ("DTPREL", "other_counter"), ("TPREL", "other_fixed")])
            expected_tls = {(ENUM_RELOC_TYPE_MIPS[f"R_MIPS_TLS_{kind}{image.elfclass}"], symbol)
                            for kind, symbol in tls_kinds}
            definitions = image.get_section_by_name(".gnu.version_d")
            versions = {a.name for _, aux in definitions.iter_versions() for a in aux}
            expected_version = "ARITH_2.0" if mode == "incompatible" else "ARITH_1.0"
            if emit_relocs:
                table = retained_code_relocations(image, section)
                if isa == "micromips" and image.elfclass == 64:
                    check_micro_gp_displacement(image, table, exported)
                if isa == "mips16" and second_updates:
                    check_mips16_tls_relocations(image, runtime_relocs, initial_exec)
            if (image["e_type"] != "ET_DYN" or image["e_entry"] or list(image.iter_segments(type="PT_INTERP"))
                    or next(dynamic.iter_tags("DT_SONAME")).soname != soname
                    or [d.needed for d in dynamic.iter_tags("DT_NEEDED")] != [TLS_PROVIDER, "libc.so.6", loader]
                    or requirements.get(TLS_PROVIDER) != ["STATE_1.0"]
                    or tls["st_info"]["type"] != "STT_TLS" or tls["st_size"] != 4
                    or not expected_tls.issubset((kind, name) for _, kind, name in runtime_relocs)
                    or expected_version not in versions or image.get_section(exported["st_shndx"]).name != section):
                raise ValueError(f"{library} has an unexpected runtime interface")
        expected = 33 + delta
        for binding, policy in (("lazy", ["-U", "LD_BIND_NOW"]), ("now", ["-E", "LD_BIND_NOW=1"])):
            result = subprocess.run([qemu, "-cpu", cpu, "-L", root, *policy, consumer, "MIPS"],
                                    capture_output=True, timeout=60)
            if mode == "incompatible":
                valid = result.returncode != 0 and not result.stdout and b"ARITH_1.0" in result.stderr
            else:
                valid = (result.returncode == expected
                         and result.stdout == b"MIPS dynamic runtime\n" and not result.stderr)
            if not valid:
                raise ValueError(f"{case}/{binding}: {result.returncode}, {result.stdout!r}, {result.stderr!r}")
            results[f"library/{mode}/{binding}"] = result.returncode
            late = subprocess.run([qemu, "-cpu", cpu, "-L", root, "-U", "LD_BIND_NOW", late_consumer, library, binding],
                                  capture_output=True, timeout=60)
            code, output = ((72, b"MIPS version unavailable\n") if mode == "incompatible"
                            else (expected, b"MIPS late TLS\n"))
            if (late.returncode, late.stdout, late.stderr) != (code, output, b""):
                raise ValueError(f"{case}/dlopen/{binding}: {late.returncode}, {late.stdout!r}, {late.stderr!r}")
            results[f"dlopen/{mode}/{binding}"] = late.returncode
            if has_reload:
                next_delta = None if mode == "incompatible" else delta
                results[f"reload/{mode}/{binding}"] = execute_reload(
                    qemu, cpu, root, reload_consumer, directory / previous / soname, library, binding,
                    original_delta if previous == "original" else updated_delta, next_delta, hashes[mode])
    for mode, path in rollbacks.items():
        for binding in ("lazy", "now"):
            results[f"rollback/{mode}/{binding}"] = execute_reload(
                qemu, cpu, root, reload_consumer, directory / mode / soname, path, binding,
                updated_delta, original_delta, hashes["original"])
            results[f"rollback-mismatch/{mode}/{binding}"] = execute_reload(
                qemu, cpu, root, reload_consumer, directory / mode / soname, path, binding,
                updated_delta, updated_delta, hashes["original"], reject_update=True)
    return results
