"""Relink an owned MIPS DSO on each host and run all combinations of executable and library definitions."""
import argparse
import hashlib
import itertools
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path("scripts").resolve()))
from check_mips_relink_dynamic import SOURCES, c_target_flags, dynamic_profiles, glibc_loader

FIXTURES = Path(__file__).resolve().parent
REFERENCE = json.loads((FIXTURES / "reference.json").read_bytes())
PROFILES = {key: profile for key, profile in dynamic_profiles((2,)) if profile.isa == "classic"}
VISIBILITIES = ("default", "protected", "hidden")
MODES = ("original", "section", "inplace")
CONSUMERS = (("library", 0, 0), ("data", 1, 0), ("function", 0, 1), ("both", 1, 1))
LIBRARY = "libcalculations.so.1"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def tool(directory, name):
    # LLD selects its driver from the invoked filename, including when ld.lld is a symlink.
    return directory.resolve() / (name + (".exe" if os.name == "nt" else ""))


def run(args, directory):
    subprocess.run(args, cwd=directory, check=True, timeout=180)


def locally_bound(visibility, policy, strong, symbol):
    return (visibility != "default" or policy == "symbolic" or
            (policy == "functions" and symbol == "function") or
            (policy == "non-weak" and symbol == strong) or
            (policy == "non-weak-functions" and symbol == strong == "function"))


def build(args, reference, case):
    old, new = args.old_tools, args.new_tools
    for directory, revision in zip((old, new), reference["forks"]):
        for name in ("clang", "ld.lld"):
            banner = subprocess.check_output([tool(directory, name), "--version"], text=True)
            assert revision in banner and "NeverSight/llvm-project" in banner
    receipts = {}
    for tag, profile in PROFILES.items():
        libdir, loader = glibc_loader(profile)
        sysroot = args.sysroots.resolve() / profile.linux_sysroot
        dest = args.root.resolve() / tag
        dest.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            for name in ("bindings.c", "calc.c", "consumer.c"):
                fixture_name = "policy-" + name if case and name != "calc.c" else name
                shutil.copyfile(FIXTURES / fixture_name, work / name)
            for name in ("libc.so.6", loader):
                shutil.copyfile(sysroot / "dynamic" / name, work / name)

            def compile_object(directory, source, obj, *options):
                run([tool(directory, "clang"), *c_target_flags(profile), "-isystem", sysroot / "include",
                     "-ffunction-sections", *options, "-c", source, "-o", obj], work)

            compile_object(old, "calc.c", "calc.o", "-DDELTA=5")
            compile_object(new, "calc.c", "new.o", "-DDELTA=9")
            compile_object(old, SOURCES / "start.S", "start.o")
            compile_object(old, SOURCES / "entry.c", "entry.o")
            for name, section, position in (("base.ld", ".calc.base", "AFTER"), ("moved.ld", ".calc.update", "BEFORE")):
                (work / name).write_text(f"SECTIONS {{ {section} : {{ *(.text.calc) }} }} INSERT {position} .text;\n")
            manifest = dict(shared=True, objects=["bindings.o", "calc.o"], original="calc.o", replacement="new.o",
                            function="calc", layout="base.ld", sectionLayout="moved.ld", section=".calc.update", linuxPageSize=4096)
            (work / "build.json").write_text(json.dumps(manifest))
            link = ["-shared", "--soname", LIBRARY]
            defines = []
            if case:
                policy = case["policy"]
                strong = case["strong"]
                defines = [f"-DSTRONG_DATA={int(strong == 'data')}", f"-DSTRONG_FUNCTION={int(strong == 'function')}"]
                if policy == "symbolic":
                    link.append("-Bsymbolic")
                elif policy != "default":
                    link.append("-Bsymbolic-" + policy)
                    manifest["symbolicBinding"] = policy
                (work / "build.json").write_text(json.dumps(manifest))
            for visibility in VISIBILITIES:
                compile_object(old, "bindings.c", "bindings.o", *defines, '-DVIS="' + visibility + '"')
                run([tool(old, "ld.lld"), *link, "-T", "base.ld", "-o", LIBRARY, "bindings.o", "calc.o"], work)
                for flavor, data, fn in CONSUMERS:
                    compile_object(old, "consumer.c", "consumer.o", f"-DDATA={data}", f"-DFUNCTION={fn}")
                    app = dest / f"{visibility}-{flavor}.elf"
                    run([tool(old, "ld.lld"), "-pie", "--dynamic-linker", f"/{libdir}/{loader}", "-rpath",
                         f"$ORIGIN/../{libdir}", "--export-dynamic-symbol=shared_bias", "--export-dynamic-symbol=shared_apply",
                         "-e", "__start", "-o", app, "start.o", "entry.o", "consumer.o", LIBRARY, "libc.so.6", loader], work)
                    key = "/".join((tag, visibility, flavor))
                    assert digest(app) == reference["consumers"][key], key
                for mode in MODES:
                    path = dest / f"{visibility}-{mode}.so"
                    if mode == "original":
                        shutil.copyfile(work / LIBRARY, path)
                    else:
                        layout = "moved.ld" if mode == "section" else "base.ld"
                        ref = work / "independent.so"
                        run([tool(new, "ld.lld"), *link, "-T", layout, "-o", ref, "bindings.o", "new.o"], work)
                        run([args.neverd.resolve(), "patch", work / LIBRARY, "--relink=build.json", f"--mode={mode}",
                             "--original-linker-path=" + str(tool(old, "ld.lld")),
                             "--linker-path=" + str(tool(new, "ld.lld")), "-o", path], work)
                        assert path.read_bytes() == ref.read_bytes(), (tag, visibility, mode)
                    key = "/".join((tag, visibility, mode))
                    receipts[key] = digest(path)
                    assert receipts[key] == reference["images"][key], key
    assert receipts == reference["images"] and len(receipts) == 54
    (args.root / "links.json").write_text(json.dumps(receipts, sort_keys=True, indent=2) + "\n")


def check_fields(path, visibility, case):
    from elftools.elf.elffile import ELFFile
    with path.open("rb") as stream:
        image = ELFFile(stream)
        symtab = image.get_section_by_name(".symtab")
        dynsym = image.get_section_by_name(".dynsym")
        dynamic = {t.entry.d_tag: t.entry.d_val for t in image.get_section_by_name(".dynamic").iter_tags()}
        width = image.elfclass // 8
        order = "little" if image.little_endian else "big"
        relocs = image.get_section_by_name(".rel.dyn")
        for field, target in (("selected_data", "shared_bias"), ("selected_fn", "shared_apply")):
            slot, = symtab.get_symbol_by_name(field)
            local, = symtab.get_symbol_by_name(target)
            rel, = [r for r in relocs.iter_relocations() if r["r_offset"] == slot["st_value"]]
            assert rel["r_info_type"] == 3
            if width == 8:
                assert (rel["r_info_type2"], rel["r_info_type3"], rel["r_info_ssym"]) == (18, 0, 0)
            section = image.get_section(slot["st_shndx"])
            at = slot["st_value"] - section["sh_addr"]
            stored = int.from_bytes(section.data()[at:at+width], order)
            index = rel["r_info_sym"]
            kind = "data" if field == "selected_data" else "function"
            policy = case["policy"] if case else "default"
            strong = case["strong"] if case else None
            offset = 4 if case and kind == "data" else 0
            if not locally_bound(visibility, policy, strong, kind):
                assert dynamic["DT_MIPS_GOTSYM"] <= index < dynamic["DT_MIPS_SYMTABNO"]
                sym = dynsym.get_symbol(index)
                assert sym.name == target and sym["st_shndx"] != "SHN_UNDEF" and stored == offset
            else:
                assert index == 0 and stored == local["st_value"] + offset


def execute(args, reference, case):
    rows = {}
    assert json.loads((args.root / "links.json").read_bytes()) == reference["images"]
    with tempfile.TemporaryDirectory() as tmp:
        for tag, profile in PROFILES.items():
            libdir, loader = glibc_loader(profile)
            src = args.root.resolve() / tag
            runtime = Path(tmp) / tag
            (runtime / libdir).mkdir(parents=True)
            (runtime / "bin").mkdir()
            for name in (loader, "libc.so.6"):
                path = runtime / libdir / name
                shutil.copyfile(args.runtimes / tag / libdir / name, path)
                path.chmod(0o755)
            cpu = "24Kf" if profile.abi == "o32" else "MIPS64R2-generic"
            for visibility, mode in itertools.product(VISIBILITIES, MODES):
                product = src / f"{visibility}-{mode}.so"
                assert digest(product) == reference["images"]["/".join((tag, visibility, mode))]
                check_fields(product, visibility, case)
                shutil.copyfile(product, runtime / libdir / LIBRARY)
                for flavor, data, fn in CONSUMERS:
                    app = runtime / "bin" / "consumer"
                    shutil.copyfile(src / f"{visibility}-{flavor}.elf", app)
                    assert digest(app) == reference["consumers"]["/".join((tag, visibility, flavor))]
                    app.chmod(0o755)
                    policy = case["policy"] if case else "default"
                    strong = case["strong"] if case else None
                    expected = 15
                    if data and not locally_bound(visibility, policy, strong, "data"):
                        expected += 8
                    if fn and not locally_bound(visibility, policy, strong, "function"):
                        expected += 12
                    for policy, options in (("lazy", ["-U", "LD_BIND_NOW"]), ("now", ["-E", "LD_BIND_NOW=1"])):
                        p = subprocess.run([profile.qemu, "-cpu", cpu, "-L", runtime, *options, app],
                                           capture_output=True, timeout=60)
                        key = "/".join((tag, visibility, mode, flavor, policy))
                        assert (p.returncode, p.stdout, p.stderr) == (
                            expected + (5 if mode == "original" else 9), f"{expected}\n".encode(), b""), key
                        rows[key] = [p.returncode, p.stdout.decode(), p.stderr.decode()]
    assert len(rows) == 432
    (args.root / "execution.json").write_text(json.dumps(rows, sort_keys=True, indent=2) + "\n")
    print("Verified 54 libraries, 72 consumers and 432 target executions.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    verbs = parser.add_subparsers(dest="action", required=True)
    builder = verbs.add_parser("build")
    for name in ("neverd", "old-tools", "new-tools", "sysroots", "root"):
        builder.add_argument("--"+name, type=Path, required=True)
    executor = verbs.add_parser("execute")
    for name in ("root","runtimes"):
        executor.add_argument("--"+name, type=Path, required=True)
    for command in (builder, executor):
        command.add_argument("--binding-policies", action="store_true")
    args = parser.parse_args()
    action = build if args.action == "build" else execute
    if args.binding_policies:
        root = args.root
        cases = json.loads((FIXTURES / "binding-policies.json").read_bytes())
        for name, case in cases.items():
            args.root = root / name
            action(args, case, case)
    else:
        action(args, REFERENCE, None)
