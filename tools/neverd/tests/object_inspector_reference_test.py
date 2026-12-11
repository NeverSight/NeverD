#!/usr/bin/env python3
"""Compare stored native fields and repaired copies with LLVM and Go readers."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from object_inspector_test import compiler_artifact, gguf_with_trailer, object_file


GO_ORACLE = """
package main

import (
	"debug/elf"
	"debug/macho"
	"debug/pe"
	"fmt"
	"os"
)

func main() {
	for i := 1; i < len(os.Args); i += 2 {
		p := os.Args[i+1]
		switch os.Args[i] {
		case "elf":
			f, e := elf.Open(p)
			if e != nil { panic(e) }
			fmt.Printf("%d %d\\n", f.Machine, f.Entry)
			if s := f.Section(".note.neverd"); s != nil {
				data, e := s.Data()
				if e != nil { panic(e) }
				fmt.Printf("%x\\n", data[len(data)-8:])
			}
			f.Close()
		case "pe", "coff":
			f, e := pe.Open(p)
			if e != nil { panic(e) }
			fmt.Printf("%d %d\\n", f.Machine, f.NumberOfSections)
			if s := f.Section(".ndmeta"); s != nil {
				data, e := s.Data()
				if e != nil { panic(e) }
				fmt.Printf("%x\\n", data[8:16])
			}
			f.Close()
		case "macho":
			f, e := macho.Open(p)
			if e != nil { panic(e) }
			fmt.Printf("%d %d\\n", f.Cpu, f.Ncmd)
			f.Close()
		case "fat":
			f, e := macho.OpenFat(p)
			if e != nil { panic(e) }
			for _, arch := range f.Arches { fmt.Printf("%d %d\\n", arch.Cpu, arch.Offset) }
			f.Close()
		}
	}
}
"""


def run(*args, env=None):
    result = subprocess.run([str(arg) for arg in args], capture_output=True, text=True,
                            env=env, timeout=60)
    if result.returncode:
        raise RuntimeError(f"{args[0]} exited {result.returncode}\n{result.stderr}\n{result.stdout}")
    return result.stdout


def read(cli, name, *args):
    return json.loads(run(cli, "objdump", name, *args, "--json"))


def value(report, name):
    row, = [row for row in report["rows"] if row["name"] == name]
    return int(row["value"], 0)


def table(report, key, name):
    row, = [row for row in report["rows"] if row["name"] == name]
    span, = [span for span in row[key] if span["kind"] == "file"]
    return int(span["start"], 0), int(span["size"], 0)


def verify_read(cli, llvm, paths):
    objdump = llvm / "llvm-objdump"
    readobj = llvm / "llvm-readobj"
    elf, pe, macho = paths
    report = read(cli, elf, "--headers")
    oracle, = json.loads(run(readobj, "--file-headers", "--sections",
                              "--elf-output-style=JSON", elf))
    assert value(report, "e_entry") == oracle["ElfHeader"]["Entry"]
    sections = read(cli, elf, "--sections")
    for entry in oracle["Sections"]:
        sec = entry["Section"]
        if sec["Name"]["Name"] == ".text":
            assert table(sections, "target", ".text") == (sec["Offset"], sec["Size"])

    report = read(cli, pe, "--headers")
    oracle = run(readobj, "--file-headers", "--sections", pe)
    assert value(report, "AddressOfEntryPoint") == int(re.search(
        r"AddressOfEntryPoint: (0x[0-9A-Fa-f]+)", oracle)[1], 16)
    assert value(report, "Machine") == int(re.search(
        r"Machine: .* \((0x[0-9A-Fa-f]+)\)", oracle)[1], 16)
    sections = read(cli, pe, "--sections")
    text = next(chunk for chunk in oracle.split("  Section {") if "Name: .text " in chunk)
    assert table(sections, "target", ".text") == (
        int(re.search(r"PointerToRawData: (0x[0-9A-Fa-f]+)", text)[1], 16),
        int(re.search(r"RawDataSize: (\d+)", text)[1]),
    )

    report = read(cli, macho, "--headers")
    oracle = run(objdump, "--macho", "--private-headers", macho)
    assert value(report, "ncmds") == int(re.search(r"MH_MAGIC_64\s+ARM64\s+\S+\s+\S+\s+\S+\s+(\d+)", oracle)[1])
    assert int(report["summary"]["entry_offset"], 16) == int(re.search(r"entryoff (\d+)", oracle)[1])
    for image in paths:
        assert "text" in run(objdump, "--section-headers", image)


def edit(cli, original, output, selected_table, root, *selection, qt_test=None):
    original_bytes = original.read_bytes()
    row, = [row for row in read(cli, original, f"--table={selected_table}", *selection)["rows"]
            if row["editable"]]
    plan = json.loads(run(cli, "objedit", original, "--new-plan", *selection))["plan"]
    assert plan["sha256"] == hashlib.sha256(original_bytes).hexdigest()
    plan["operations"] = [{"field": row["id"], "old_bytes": row["bytes"],
                           "new_bytes": b"Revised!".hex()}]
    specification = root / "plan.json"
    specification.write_text(json.dumps(plan), encoding="ascii")
    preview = json.loads(run(cli, "objedit", original, "--plan", specification))
    receipt = json.loads(run(cli, "objedit", original, "--plan", specification, "--apply", "-o", output))
    assert receipt["published"] and preview["changes"] == receipt["changes"]
    actual = output.read_bytes()
    changed = {i for i, (a, b) in enumerate(zip(original_bytes, actual)) if a != b}
    covered = set()
    for span in preview["changes"]:
        p, n = int(span["range"]["start"], 0), int(span["range"]["size"], 0)
        covered.update(range(p, p + n))
    assert len(actual) == len(original_bytes) and changed == covered
    assert original.read_bytes() == original_bytes
    if qt_test:
        replayed = output.with_name("qt-" + output.name)
        saved = replay(qt_test, original, specification, replayed)
        reopened = output.with_name("cli-replay-" + output.name)
        run(cli, "objedit", original, "--plan", saved, "--apply", "-o", reopened)
        assert replayed.read_bytes() == actual == reopened.read_bytes()
    return row


def replay(qt, source, plan, output):
    saved = plan.with_name("qt-" + output.name + ".json")
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen",
               NEVERD_OBJECT_REPLAY_INPUT=str(source),
               NEVERD_OBJECT_REPLAY_PLAN=str(plan),
               NEVERD_OBJECT_REPLAY_OUTPUT=str(output),
               NEVERD_OBJECT_REPLAY_SAVED_PLAN=str(saved))
    run(qt.resolve(), "replayPreparedPlan", env=env)
    expected = json.loads(plan.read_text())
    observed = json.loads(saved.read_text())
    assert observed == expected, (observed, expected)
    return saved


def macho_note(cpu, sub):
    return struct.pack("<8I", 0xfeedfacf, cpu, sub, 1, 1, 40, 0, 0) + \
        struct.pack("<II16sQQ", 0x31, 40, b"NeverD", 72, 8) + b"Original"


def pe_with_overlay(machine, pe32, subsystem=3):
    image = bytearray(0x400)
    image[:2] = b"MZ"
    struct.pack_into("<I", image, 0x3c, 0x80)
    image[0x80:0x84] = b"PE\0\0"
    width = 224 if pe32 else 240
    struct.pack_into("<HHIIIHH", image, 0x84, machine, 1, 0, 0, 0, width, 2)
    start = 0x98
    struct.pack_into("<H", image, start, 0x10b if pe32 else 0x20b)
    struct.pack_into("<II", image, start + 32, 0x1000, 0x200)
    struct.pack_into("<IIIH", image, start + 56, 0x2000, 0x200, 1, subsystem)
    struct.pack_into("<I", image, start + (92 if pe32 else 108), 16)
    section = start + width
    image[section:section + 5] = b".data"
    struct.pack_into("<IIII", image, section + 8, 0x10, 0x1000, 0x200, 0x200)
    struct.pack_into("<I", image, section + 36, 0x40000040)
    return image + b"NeverD\1\0Original"


def verify_writers(cli, go, directory, qt_test):
    oracle = directory / "check.go"
    oracle.write_text(GO_ORACLE, encoding="utf-8")
    args, expected = [], []
    for elf64, byte_order in [(True, "<"), (True, ">"), (False, "<"), (False, ">")]:
        source = directory / "field.o"
        source.write_bytes(object_file(elf64, byte_order))
        output = directory / ("elf-%d-%s.o" % (elf64, "le" if byte_order == "<" else "be"))
        edit(cli, source, output, "notes", directory, qt_test=qt_test)
        args += ["elf", output]
        expected += [f"{(62 if byte_order == '<' else 21) if elf64 else 8} 0", b"Revised!".hex()]
    for machine in (0x14c, 0x8664, 0x1c4, 0xaa64):
        coff = bytearray(60)
        struct.pack_into("<HH", coff, 0, machine, 1)
        coff[20:27] = b".ndmeta"
        struct.pack_into("<II", coff, 36, 16, 60)
        struct.pack_into("<I", coff, 56, 0x840)
        source = directory / "field.obj"
        source.write_bytes(coff + b"NeverD\1\0Original" + bytes(52))
        output = directory / f"coff-{machine:x}.obj"
        edit(cli, source, output, "metadata", directory, qt_test=qt_test)
        args += ["coff", output]
        expected += [f"{machine} 1", b"Revised!".hex()]
    for machine, pe32 in [(0x14c, True), (0x8664, False), (0x1c4, True), (0xaa64, False)]:
        source = directory / "field.exe"
        source.write_bytes(pe_with_overlay(machine, pe32))
        output = directory / f"pe-{machine:x}.exe"
        edit(cli, source, output, "metadata", directory, qt_test=qt_test)
        assert output.read_bytes().endswith(b"NeverD\1\0Revised!")
        args += ["pe", output]
        expected += [f"{machine} 1"]
    for machine, pe32, architecture in [(0x5032, True, "riscv32"), (0x5064, False, "riscv64")]:
        source = directory / f"uefi-{machine:x}.efi"
        source.write_bytes(pe_with_overlay(machine, pe32, subsystem=10))
        assert read(cli, source, "--headers")["summary"]["architecture"] == architecture
        metadata = read(cli, source, "--table=metadata")
        assert all(not row["editable"] for row in metadata["rows"])
    x64, arm = 0x1000007, 0x100000c
    for cpu, sub in [(x64, 3), (arm, 0)]:
        thin = directory / f"thin-{cpu}.macho"
        thin.write_bytes(macho_note(cpu, sub))
        output = directory / f"output-{cpu}.macho"
        edit(cli, thin, output, "notes", directory, qt_test=qt_test)
        args += ["macho", output]
        expected += [f"{cpu} 1"]
    fat = directory / "universal"
    data = bytearray(0x250)
    struct.pack_into(">II", data, 0, 0xcafebabe, 2)
    for i, (cpu, sub) in enumerate([(x64, 3), (arm, 0)]):
        selected = 0x100 * (i + 1)
        note = macho_note(cpu, sub)
        struct.pack_into(">5I", data, 8 + i * 20, cpu, sub, selected, len(note), 8)
        data[selected:selected + len(note)] = note
    fat.write_bytes(data)
    written = directory / "universal-changed"
    row = edit(cli, fat, written, "notes", directory, "--slice=1", qt_test=qt_test)
    assert row["encoding"] == [{"kind": "file", "start": "0x248", "size": "0x8"},
                               {"kind": "slice", "start": "0x48", "size": "0x8"}]
    assert written.read_bytes()[:0x200] == data[:0x200]
    args += ["fat", written]
    expected += [f"{x64} 256", f"{arm} 512"]
    assert run(go, "run", oracle, *args).splitlines() == expected


def verify_domain_plans(cli, qt, root):
    evm = root / "contract.json"
    artifact = compiler_artifact(True)
    evm.write_text(json.dumps(artifact), encoding="ascii")
    evm_edit = root / "changed-contract.json"
    edit(cli, evm, evm_edit, "annotations", root, "--input-kind=evm",
         "--profile=compiler-json", qt_test=qt)
    after = json.loads(evm_edit.read_text(encoding="ascii"))
    for key in ("bytecode", "deployedBytecode", "metadata"):
        assert after[key] == artifact[key]

    source = root / "weights.gguf"
    source.write_bytes(gguf_with_trailer())
    for kind in ("gguf", "js"):
        if kind == "js":
            source = root / "example.js"
            source.write_text("const result = 1 + 2;\n", encoding="ascii")
        settings = json.loads(run(cli, "objedit", source, "--new-plan"))["plan"]
        if kind == "gguf":
            settings["mode"] = "gguf_reconstruction"
            settings["policy"] = {"template_policy": "replace", "template_text": "new " * 24}
        plan = root / "domain-plan.json"
        plan.write_text(json.dumps(settings), encoding="ascii")
        export_cli = root / f"cli-{kind}"
        export_qt = root / f"qt-{kind}"
        report = json.loads(run(cli, "objedit", source, "--plan", plan, "--apply", "-o", export_cli))
        assert report["published"]
        saved = replay(qt, source, plan, export_qt)
        replayed = root / f"cli-replay-{kind}"
        run(cli, "objedit", source, "--plan", saved, "--apply", "-o", replayed)
        if kind == "gguf":
            assert export_cli.read_bytes() == export_qt.read_bytes() == replayed.read_bytes()
        else:
            for name in ("candidate.js", "original.js"):
                assert (export_cli / name).read_bytes() == (export_qt / name).read_bytes()
                assert (export_cli / name).read_bytes() == (replayed / name).read_bytes()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", required=True, type=Path)
    parser.add_argument("--llvm-directory", required=True, type=Path)
    parser.add_argument("--go", default="go")
    parser.add_argument("--qt-test", type=Path)
    parser.add_argument("--corpus", required=True, type=Path)
    args = parser.parse_args()
    verify_read(args.neverd, args.llvm_directory,
                [args.corpus / ("symbols" + ext) for ext in (".elf", ".exe", ".macho")])
    with tempfile.TemporaryDirectory(prefix="neverd-reference-") as temporary:
        verify_writers(args.neverd, args.go, Path(temporary), args.qt_test)
        if args.qt_test:
            verify_domain_plans(args.neverd, args.qt_test, Path(temporary))
    print("LLVM structured fields and Go independent writer checks passed")


if __name__ == "__main__":
    main()
