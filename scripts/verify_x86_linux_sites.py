#!/usr/bin/env python3
"""Replay x86 WARN and static-key fixtures in a diskless QEMU Linux guest.

'prepare' uses NeverD, clang, ld.lld and pyelftools. 'boot' runs on Linux
with a matching x86 Kbuild tree, cross compiler, static BusyBox and QEMU.
No guest modules are loaded on the host. See unittests/fixtures/x86/linux-sites/README.md.
"""

import argparse
import io
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

FIXTURE = Path(__file__).resolve().parents[1] / "unittests/fixtures/x86/linux-sites"
ROUTES = {"HighC": [], "LLVMC": ["--llvm"], "LLVMC-O0": ["--llvm", "--llvm-opt=O0"]}
OPTS = ("-O0", "-O2")
CASES = ["input"] + [f"project.{mode}{opt}" for mode in ROUTES for opt in OPTS]
FUNCTIONS = ("nd_resume", "nd_once", "nd_branch2_0", "nd_branch2_1",
             "nd_branch5_0", "nd_branch5_1", "nd_nested")


def run(*args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def image_storage(work, declarations, cc):
    """Provide LLVMC's external image object, not replacements for its sites."""
    from elftools.elf.elffile import ELFFile

    image = ELFFile(io.BytesIO((work / "linked").read_bytes()))
    (name, length), = declarations
    base = int(name[4:], 16)
    data = bytearray(int(length))
    for segment in image.iter_segments():
        if segment["p_type"] != "PT_LOAD":
            continue
        start = segment["p_vaddr"] - base
        if start < 0 or start + segment["p_memsz"] > len(data):
            raise ValueError("fixture segment outside declared image storage")
        data[start:start + segment["p_filesz"]] = segment.data()

    key, = image.get_section_by_name(".symtab").get_symbol_by_name("nd_key")
    offset = key["st_value"] - base
    if not (0 <= offset <= len(data) - 64 and offset % 8 == 0
            and key["st_size"] == 64 and not any(data[offset:offset + 64])):
        raise ValueError("expected aligned, initially disabled static key")
    (work / "backing.bin").write_bytes(data)
    (work / "backing.s").write_text(
        f'.data\n.balign 16\n.globl {name}\n{name}: .incbin "backing.bin"\n'
        f'.globl nd_key\n.set nd_key, {name} + {offset}\n'
        '.section .note.GNU-stack,"",@progbits\n')
    run(*cc, "backing.s", "-o", "backing.o", cwd=work)


def prepare(args, work):
    work.mkdir(parents=True, exist_ok=False)
    wide = args.arch == "amd64"
    target = "x86_64" if wide else "i386"
    cc = ["clang", "-target", target + "-linux-gnu", "-c"]
    ld = ["ld.lld", "-m", "elf_x86_64" if wide else "elf_i386"]
    run(*cc, FIXTURE / "sites.S", "-o", work / "input.o")
    run(*cc, "-DLINKED_IMAGE", FIXTURE / "sites.S", "-o", work / "image.o")
    run(*ld, "-e", "nd_resume", work / "image.o", "-o", work / "linked")

    # Each single-entry HighC output tentatively defines the same nd_key.
    # Coalesce it as common storage. Never patch the generated C.
    flags = ["-Wno-deprecated-non-prototype", "-ffreestanding", "-fcommon", "-fno-strict-aliasing",
             "-fno-pic", "-mno-sse", "-mno-mmx", "-mno-sse2"]
    flags += ["-mcmodel=kernel", "-mno-red-zone"] if wide else ["-mregparm=3"]
    declarations = set()
    for mode, options in ROUTES.items():
        units = []
        for name in FUNCTIONS:
            src = work / f"{mode}.{name}.c"
            run(args.neverd, "decompile", work / "linked", "--func=" + name,
                *options, "-o", src)
            text = src.read_text()
            section = "__bug_table" if name in ("nd_resume", "nd_once") else "__jump_table"
            if text.count(section) != 1 or "__builtin_trap" in text:
                raise ValueError(f"{src}: missing or duplicated site or unexpected trap")
            if options:
                declarations.update(re.findall(r"extern uint8_t (unk_[\da-fA-F]+)\[(\d+)\]", text))
            units.append(src)
        for opt in OPTS:
            for src in units:
                run(*cc, *flags, opt, src, "-o", src.with_suffix(".o"))
            run(*ld, "-r", *(src.with_suffix(".o") for src in units),
                "-o", work / f"project.{mode}{opt}.o")
    image_storage(work, declarations, cc)


def check_log(text, arch):
    """Require both the real kernel reports and the ordered guest observations."""
    machine = "x86_64" if arch == "amd64" else "i686"
    if (not re.search(rf"^ND_GUEST \S+ {machine}$", text, re.M)
            or "Kernel panic" in text or text.count("ND_DONE status=0") != 1
            or "Power down" not in text.partition("ND_DONE status=0")[2]):
        raise ValueError("wrong guest, incomplete boot, or failed selftest")
    expected = [
        "phase=0 enabled=0 branches=7,13,7,13",
        "regular begin", "101 nd_resume", "regular resumed=23",
        "once begin", "102 nd_once", "once continued twice",
        "phase=1 enabled=1 branches=13,7,13,7",
        "phase=2 enabled=0 branches=7,13,7,13",
        "phase=3 enabled=1 branches=13,7,13,7",
        "phase=4 enabled=0 branches=7,13,7,13", "ok",
    ]
    # The guest explicitly runs the reference first, then the shell glob.
    # A stale success marker, a missing unload, or reusing a case is a failure.
    labels = sorted(f"/{name}.ko" for name in CASES)
    starts = re.findall(r"^ND_CASE (.+)$", text, re.M)
    ends = re.findall(r"^ND_END (.+)$", text, re.M)
    if starts != labels or ends != [f"{label} status=0" for label in labels]:
        raise ValueError("wrong case order or failed module load/unload")
    for chunk in text.split("\nND_CASE ")[1:]:
        label, _, body = chunk.partition("\n")
        events_text, end, tail = body.partition(f"ND_END {label} status=0")
        if not end or "ND_TEST " in tail or "WARNING: CPU:" in tail or "ND_DONE " in events_text:
            raise ValueError(f"events outside test module lifetime: {label}")
        events = []
        for line in events_text.splitlines():
            if "WARNING: CPU:" in line:
                location = re.search(r" at neverd_continuation\.c:(\d+ \w+)\+.*\[ndcheck\]", line)
                if not location:
                    raise ValueError(line)
                events.append(location[1])
            elif "ND_TEST " in line:
                events.append(line.partition("ND_TEST ")[2])
        if events != expected:
            raise ValueError(f"{label}: wrong continuation, reporting or branch: {events}")


def boot(args, work):
    wide = args.arch == "amd64"
    qemu = "qemu-system-" + ("x86_64" if wide else "i386")
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "root"
        for name in ("bin", "dev", "sys", "proc"):
            (root / name).mkdir(parents=True)
        shutil.copy(args.busybox, root / "bin/busybox")
        shutil.copy(FIXTURE / "init", root)
        for case in CASES:
            # Never let an incremental Kbuild reuse a previous case's module.
            mod = Path(tmp) / case
            mod.mkdir()
            for name in ("Kbuild", "selftest.c"):
                shutil.copy(FIXTURE / name, mod)
            objects = [work / (case + ".o")]
            if case.startswith("project.LLVMC"):
                objects.append(work / "backing.o")
            run(args.cross_compile + "ld", "-r", "-d", *objects, "-o",
                mod / "projected.o_shipped")
            run("make", "-s", "-C", args.headers, "ARCH=x86",
                "CROSS_COMPILE=" + args.cross_compile, "CC=" + args.cross_compile + "gcc",
                "M=" + str(mod), "modules")
            shutil.copy(mod / "ndcheck.ko", root / (case + ".ko"))
        initrd = Path(tmp) / "initrd"
        files = "".join(f"{p.relative_to(root)}\n" for p in sorted(root.rglob("*")))
        with initrd.open("wb") as output:
            run("cpio", "--quiet", "-o", "-H", "newc", input=files.encode(),
                cwd=root, stdout=output)
        log = work / "serial.log"
        with log.open("wb") as output:
            run(qemu, "-accel", "tcg", "-cpu", "max", "-smp", "2", "-m", "768",
                "-nodefaults", "-display", "none", "-serial", "stdio", "-no-reboot",
                "-monitor", "none", "-nic", "none", "-kernel", args.kernel,
                "-initrd", initrd, "-append", "console=ttyS0 rdinit=/init panic=1",
                stdout=output, stderr=subprocess.STDOUT, timeout=240)
        check_log(log.read_text(errors="replace"), args.arch)
        print(f"{args.arch}: {len(CASES)} cases passed; {log}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subs = parser.add_subparsers(required=True)
    for action in (prepare, boot):
        p = subs.add_parser(action.__name__)
        p.set_defaults(action=action)
        p.add_argument("arch", choices=("amd64", "i386"))
        p.add_argument("directory", type=Path)
        if action is prepare:
            p.add_argument("--neverd", required=True)
        else:
            p.add_argument("--kernel", required=True)
            p.add_argument("--headers", required=True)
            p.add_argument("--busybox", required=True)
            p.add_argument("--cross-compile", default="")
    args = parser.parse_args()
    args.action(args, args.directory.resolve() / args.arch)


if __name__ == "__main__":
    main()
