"""Verify MIPS shared-library symbol binding and version defaults from retained link inputs."""
import argparse
import json
from pathlib import Path
import tempfile

from check_mips_elf_relink import MODES, c_target_flags, digest, run, tools_in
from check_mips_relink_dynamic import SOURCES, dynamic_profiles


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


def check_default_versions(profile, old, new, cli, work):
    # Each alternative keeps both symbol names and both version definitions.
    for obj, tools, flags in (("base.o", old, ["-DDELTA=5"]), ("update.o", new, ["-DDELTA=9"]),
                              ("function.o", new, ["-DDELTA=9", "-DSWAP_FUNCTION"]),
                              ("data.o", new, ["-DDELTA=9", "-DSWAP_DATA"])):
        run([tools.clang, *c_target_flags(profile), "-ffunction-sections", *flags,
             "-c", SOURCES / "versioned.c", "-o", obj], cwd=work)
    versions = "VERSION { MIPS_1 { }; MIPS_2 { global: hook; bias; calc; local: *; } MIPS_1; }\n"
    for name, placement in (("base.ld", ".calc.base"), ("moved.ld", ".calc.update ALIGN(4096) + 16384")):
        (work / name).write_text(versions + f"SECTIONS {{ {placement} : {{ *(.text.calc) }} }} INSERT AFTER .text;\n")
    options = ["-shared", "--soname=libdual.so.1"]
    run([old.lld, *options, "-T", "base.ld", "-o", "original.so", "base.o"], cwd=work)
    manifest = dict(shared=True, objects=["base.o"], original="base.o", function="calc",
                    layout="base.ld", sectionLayout="moved.ld", section=".calc.update")
    patch = patch_command(cli, work, old, new)
    target = work / "updated.so"
    for mode in MODES:
        layout = "moved.ld" if mode == "section" else "base.ld"
        run([new.lld, *options, "-T", layout, "-o", "reference.so", "update.o"], cwd=work)
        for obj in ("update.o", "function.o", "data.o"):
            (work / "build.json").write_text(json.dumps({**manifest, "replacement": obj}))
            error = None if obj == "update.o" else "relink changed shared library exports or symbol versions"
            run([*patch, "--mode=" + mode], cwd=work, error=error)
            if target.read_bytes() != (work / "reference.so").read_bytes():
                raise ValueError(f"{profile.name} {mode} {obj} did not retain the version-compatible output")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", required=True, type=Path)
    parser.add_argument("--tools", required=True, type=Path)
    parser.add_argument("--original-tools", type=Path)
    args = parser.parse_args()
    old = tools_in((args.original_tools or args.tools).resolve())
    new = tools_in(args.tools.resolve())
    for name, profile in dynamic_profiles((2,)):
        if profile.isa == "classic":
            with tempfile.TemporaryDirectory(prefix=name + "-binding-") as temp:
                check(profile, old, new, args.neverd.resolve(), Path(temp))
                check_default_versions(profile, old, new, args.neverd.resolve(), Path(temp))
            print(f"{name}: five shared-library binding policies passed, including both default-version controls")


if __name__ == "__main__":
    main()
