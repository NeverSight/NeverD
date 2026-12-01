"""Exercise typed C++ exceptions with the GNU and NeverSight MIPS unwinders."""

from dataclasses import replace
import json
import shutil
from pathlib import Path
import stat
import tempfile

from check_mips_elf_relink import ABIS, FIXTURES, MODES, Profile, digest, encode, execute_image, inspect_elf, run


SOURCES = FIXTURES / "unwind"
EXITS = {"original": 41, "section": 73, "inplace": 73, "outer-catch": 181}


def typed_profiles(coverage):
    if coverage == "mips16":
        yield Profile("o32", True, isa="mips16"), Path("typed-cxx")
        return
    for release in (2, 6):
        for abi in ABIS:
            for little in (False, True):
                isa = "mips16" if abi == "o32" and release == 2 else "classic"
                profile = Profile(abi, little, isa=isa, release=release)
                name = f"{profile.name}-r{release}"
                yield profile, Path("typed-cxx") / name
                if coverage == "all-encodings":
                    if isa == "mips16":
                        yield replace(profile, isa="classic"), Path("typed-cxx") / ("classic-" + name)
                    yield replace(profile, isa="micromips"), Path("typed-cxx") / ("micromips-" + name)


def second_update_profile(profile):
    return profile.release == 2 and profile.isa == "classic"


def second_update_cases(first):
    other = "section" if first == "inplace" else "inplace"
    # Case name, requested mode, final slot, replacement object and process exit.
    return ((first + "-restore-inplace", "inplace", first, "calc.o", EXITS["original"]),
            (first + "-restore-section", "section", other, "calc.o", EXITS["original"]),
            (first + "-outer-section", "section", other, "outer.o", EXITS["outer-catch"]))


def build_typed_group(args, profiles, sdk, *, original_tools=None, caller_tools=None, original_fixture="scalar",
                      second_updates=False):
    profile = profiles[0][0]
    original_clang, original_lld, original_llvm = original_tools or (args.clang, args.lld, args.llvm)
    caller_clang, caller_llvm = caller_tools or (original_clang, original_llvm)
    fixture = original_fixture if original_tools or caller_tools else "class"
    runtime = original_llvm / "libunwind"
    target = profile.linux_sysroot
    abi = {"o32": "32", "n32": "n32", "n64": "64"}[profile.abi]
    flags = ["--target=" + target, "-mabi=" + abi, "-march=" + profile.cpu, "-O2", "-fPIC",
             "-ffunction-sections", "-fdata-sections", "-funwind-tables", "-fno-optimize-sibling-calls"]

    def includes(llvm):
        return ["-nostdinc", "-isystem", llvm / "clang/lib/Headers", "-isystem",
                args.headers / target / "include", "-I", llvm / "libunwind/include"]

    archives = [sdk / name for name in ("libsupc++.a", "libgcc.a", "libgcc_eh.a", "libc.a")]
    with tempfile.TemporaryDirectory(prefix="mips typed unwind ") as temp:
        build = Path(temp)
        fork_objects = []
        for name in ("libunwind.cpp", "UnwindLevel1.c", "UnwindLevel1-gcc-ext.c",
                     "UnwindRegistersSave.S", "UnwindRegistersRestore.S"):
            obj = build / (Path(name).stem + ".o")
            options = (["-std=c++17", "-fno-rtti", "-fno-exceptions", "-fno-threadsafe-statics",
                        "-fno-use-cxa-atexit"] if name.endswith(".cpp") else [])
            run([original_clang, *flags, *includes(original_llvm), "-D_GNU_SOURCE", "-D_LIBUNWIND_IS_BAREMETAL",
                 "-D_LIBUNWIND_IS_NATIVE_ONLY", "-DNDEBUG", *options, "-c", runtime / "src" / name, "-o", obj])
            fork_objects.append(obj)

        high_layout = (SOURCES / "n64_high.ld").read_text() if fixture != "scalar" and profile.abi == "n64" else ""
        for mode, section, address in (("inplace", ".calc.original", "ALIGN(16)"),
                                       ("section", ".calc.update", "(ALIGN(4096) + 4096)")):
            # The linked glibc __start is local. Both slots follow .text so its address stays fixed.
            layout = (f"ENTRY(__start)\nSECTIONS {{ {section} {address} : "
                      "{ *(.code_calc) } } INSERT AFTER .text;\n"
                      "PROVIDE(__eh_frame_start = ADDR(.eh_frame));\n"
                      "PROVIDE(__eh_frame_end = ADDR(.eh_frame) + SIZEOF(.eh_frame));\n"
                      "PROVIDE(__eh_frame_hdr_start = 0);\nPROVIDE(__eh_frame_hdr_end = 0);\n")
            (build / (mode + ".ld")).write_text(high_layout + layout)

        # Link the distribution's static CRT, libc and C++ ABI into ordinary
        # relocatable inputs. The fixture needs a read/write, non-executable stack.
        partial = [original_lld, "-r", "-z", "noexecstack"]
        run([*partial, "-o", build / "crt-last.o", sdk / "crtend.o", sdk / "crtn.o"])
        for profile, directory in profiles:
            output = args.root / directory
            cxx = ["-std=c++17", "-fexceptions"]
            if fixture != "scalar":
                cxx.append("-DTEST_NESTED_RETHROW")
            if fixture == "class":
                cxx.append("-DTEST_CLASS_CATCH")
            if profile.isa != "classic":
                cxx.append("-DTEST_" + profile.isa.upper() + "_CALC")
            run([caller_clang, *flags, *includes(caller_llvm), *cxx, "-c", SOURCES / "typed_driver.cpp", "-o", build / "main.o"])
            for name, bias, catch_type in (("calc", 29, "int"), ("updated", 61, "int"), ("outer", 61, "long")):
                compiler, llvm = (original_clang, original_llvm) if name == "calc" else (args.clang, args.llvm)
                # The old objects still identify their compiler. A second producer
                # string can move the section table and change the loaded ELF header.
                ident = ["-fno-ident"] if original_tools and name != "calc" else []
                run([compiler, *flags, *includes(llvm), *cxx, *ident, f"-DBIAS={bias}", f"-DCATCH_TYPE={catch_type}",
                     "-c", SOURCES / "typed_calc.cpp", "-o", build / (name + ".o")])

            summary = {}
            for provider, objects in (("fork", fork_objects), ("gnu", [])):
                out = output / provider
                out.mkdir(parents=True, exist_ok=True)
                link_map = build / "support.map"
                run([*partial, f"-Map={link_map}", "-o", build / "support.o",
                     sdk / "crt1.o", sdk / "crti.o", sdk / "crtbeginT.o", build / "main.o",
                     *objects, "--start-group", *archives, "--end-group"])
                expected = {"__gxx_personality_v0": "libsupc++.a(eh_personality.o)",
                            "_Unwind_RaiseException": ("UnwindLevel1.o" if provider == "fork"
                                                       else "libgcc_eh.a(unwind-dw2.o)")}
                owners = {}
                origin = ""
                for line in link_map.read_text(encoding="utf-8").splitlines():
                    if ":(" in line:
                        origin = line.split(":(", 1)[0]
                    elif words := line.split():
                        if words[-1] in expected:
                            owners[words[-1]] = origin
                if any(not owners.get(name, "").endswith(obj) for name, obj in expected.items()):
                    raise ValueError(f"{provider}: unexpected C++ personality or unwinder in the link map")
                summary[provider] = link_typed_cxx(args, build, out, original_lld,
                                                   second_updates=second_updates and second_update_profile(profile))
            encode(output / "products.json", summary)


def preserve_comment_extent(layout, link_map):
    # The section-table offset is part of the loaded ELF header. Keep the
    # original .comment position and extent when a newer producer string is shorter.
    with link_map.open(encoding="utf-8") as lines:
        output_column = next(lines).index("Out")
        previous = None
        for line in lines:
            name = line[output_column:].rstrip()
            if not name.startswith("."):
                continue
            if name == ".comment" and previous:
                size = int(line[:output_column].split()[2], 16)
                reserved = layout.with_name("inplace-reserved.ld")
                reserved.write_text(
                    layout.read_text() +
                    f"SECTIONS {{ .comment 0 : {{ *(.comment) . = MAX(., {size}); }} }} INSERT AFTER {previous};\n")
                return reserved
            previous = name
    raise ValueError("missing .comment or preceding output section in the C++ fixture link map")


def link_typed_cxx(args, build, out, original_lld=None, *, second_updates=False):
    original_lld = original_lld or args.lld
    objects = ["support.o", "calc.o", "crt-last.o"]
    manifest = dict(objects=objects, original="calc.o", replacement="updated.o", function="calc",
                    layout="inplace.ld", sectionLayout="section.ld", section=".calc.update", linuxPageSize=65536)
    manifest_path = build / "relink.json"
    original = out / "original.elf"
    inplace = build / "inplace.ld"
    original_map = build / "original.map"
    upgrading = original_lld != args.lld
    run([original_lld, "-static", "-T", inplace, *([f"-Map={original_map}"] if upgrading else []),
         "-o", original, *(build / obj for obj in objects)])
    if upgrading:
        inplace = preserve_comment_extent(inplace, original_map)
        manifest["layout"] = inplace.name
    command = [args.neverd, "patch", original, f"--relink={manifest_path}", f"--linker-path={args.lld}"]
    if upgrading:
        command.append(f"--original-linker-path={original_lld}")
    for case, mode, replacement in (("section", "section", "updated.o"), ("inplace", "inplace", "updated.o"),
                                    ("outer-catch", "section", "outer.o")):
        encode(manifest_path, {**manifest, "replacement": replacement})
        output = out / (case + ".elf")
        run([*command, f"--mode={mode}", "-o", output])
        reference = build / "direct.elf"
        run([args.lld, "-static", "-T", inplace if mode == "inplace" else build / "section.ld", "-o", reference,
             build / "support.o", build / replacement, build / "crt-last.o"])
        if digest(output) != digest(reference):
            raise ValueError(f"{out.name}/{case}: output differs from the independent full link")
    # The changed catch type also changes loaded exception data outside calc.
    previous = out / "inplace.elf"
    before = digest(previous), stat.S_IMODE(previous.stat().st_mode)
    run([*command, "--mode=inplace", "-o", previous], error="inplace relink changed other loaded bytes")
    if before != (digest(previous), stat.S_IMODE(previous.stat().st_mode)):
        raise ValueError(f"{out.name}: rejected catch-type change replaced the previous executable")
    if second_updates:
        link_second_typed_updates(args, build, out, manifest)
    return {case: digest(out / (case + ".elf")) for case in EXITS}


def link_second_typed_updates(args, build, out, manifest):
    # The first link staged its replacement under calc.o's original name.
    current = build / "current" / "calc.o"
    current.parent.mkdir(exist_ok=True)
    shutil.copyfile(build / manifest["replacement"], current)
    name = current.relative_to(build).as_posix()
    objects = [name if obj == manifest["original"] else obj for obj in manifest["objects"]]
    manifest_path = build / "second-relink.json"
    layouts = {"inplace": (manifest["layout"], ".calc.original"),
               "section": (manifest["sectionLayout"], ".calc.update")}
    products = {}
    for first in MODES:
        previous = out / (first + ".elf")
        old_layout = layouts[first][0]
        moved_layout, section = layouts["section" if first == "inplace" else "inplace"]
        second = dict(manifest, original=name, objects=objects, layout=old_layout,
                      sectionLayout=moved_layout, section=section)
        command = [args.neverd, "patch", previous, f"--relink={manifest_path}", f"--linker-path={args.lld}"]
        for case, mode, slot, replacement, _ in second_update_cases(first):
            encode(manifest_path, dict(second, replacement=replacement))
            target = out / (case + ".elf")
            run([*command, f"--mode={mode}", "-o", target])
            direct = build / "second-direct.elf"
            inputs = [build / (replacement if obj == name else obj) for obj in objects]
            run([args.lld, "-static", "-T", build / layouts[slot][0], "-o", direct, *inputs])
            products[case] = digest(target)
            if products[case] != digest(direct):
                raise ValueError(f"{out.name}/{case}: output differs from the independent second link")

        # Catching long instead of int changes a loaded exception table outside calc.
        kept = out / (first + "-restore-inplace.elf")
        before = products[first + "-restore-inplace"], stat.S_IMODE(kept.stat().st_mode)
        encode(manifest_path, dict(second, replacement="outer.o"))
        run([*command, "--mode=inplace", "-o", kept], error="inplace relink changed other loaded bytes")
        if before != (digest(kept), stat.S_IMODE(kept.stat().st_mode)):
            raise ValueError(f"{out.name}/{first}: rejected catch-type change replaced the second update")
    encode(out / "second-products.json", products)


def execute_typed_cxx(root, profile, *, all_encodings=False, original_producer=None, second_updates=False):
    from elftools.elf.elffile import ELFFile

    products = json.loads((root / "products.json").read_text())
    if set(products) != {"gnu", "fork"} or any(set(row) != EXITS.keys() for row in products.values()):
        raise ValueError("Unexpected typed C++ programs")
    # The distribution supplies an o32 R6 microMIPS Linux CPU. Its other
    # microMIPS Linux models lack the required GPR width or FPU.
    qemu = profile.isa != "micromips" or (profile.abi == "o32" and profile.release == 6)
    model = not qemu or (all_encodings and profile.isa != "mips16")
    next_cases = {}
    if second_updates and second_update_profile(profile):
        for first in MODES:
            for case, _, slot, _, status in second_update_cases(first):
                next_cases[case] = (slot, status)
    statuses = {**EXITS, **{case: status for case, (_, status) in next_cases.items()}}
    results = {}
    second_results = {}
    for provider, files in products.items():
        if next_cases:
            additions = json.loads((root / provider / "second-products.json").read_text())
            if additions.keys() != next_cases.keys():
                raise ValueError(f"{provider}: incomplete second-update set")
            files = {**files, **additions}
        placements = {}
        for case, expected in statuses.items():
            path = root / provider / (case + ".elf")
            if digest(path) != files[case]:
                raise ValueError(f"{provider}/{case}: file digest changed")
            with path.open("rb") as stream:
                image = ELFFile(stream)
                if case == "original" and original_producer is not None:
                    comment = image.get_section_by_name(".comment")
                    entries = comment.data().split(b"\0") if comment else ()
                    producers = {item for item in entries if item.startswith(b"clang version ")}
                    if producers != {original_producer}:
                        raise ValueError(f"{path}: expected only the original Clang producer, found {sorted(producers)}")
                stacks = [segment["p_flags"] for segment in image.iter_segments()
                          if segment["p_type"] == "PT_GNU_STACK"]
                if stacks != [6]:
                    raise ValueError(f"{provider}/{case}: expected a read/write stack")
                placement = inspect_elf(image, profile)
                placements[case] = placement
                if model:
                    from mips_glibc_runtime import execute_glibc_fixture
                    execute_glibc_fixture(image, profile, expected)
                if qemu:
                    execute_image(path, image, profile, expected)
        if (placements["inplace"] != placements["original"]
                or placements["original"]["section"] != ".calc.original"
                or any(placements[case]["section"] != ".calc.update"
                       or placements[case]["va"] == placements["original"]["va"]
                       for case in ("section", "outer-catch"))):
            raise ValueError(f"{provider}: incorrect typed C++ function placement")
        if next_cases:
            second_results[provider] = {}
            for case, (slot, status) in next_cases.items():
                destination = placements[slot]
                actual = placements[case]
                if (actual["section"], actual["va"]) != (destination["section"], destination["va"]):
                    raise ValueError(f"{provider}/{case}: incorrect second-update placement")
                second_results[provider][case] = dict(actual, exit=status, sha256=files[case])
        results[provider] = dict(EXITS)
    encode(root / "execution.json", results)
    if next_cases:
        encode(root / "second-execution.json", second_results)
