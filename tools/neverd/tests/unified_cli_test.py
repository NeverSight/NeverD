#!/usr/bin/env python3
"""Run migrated commands through one real CLI, including from a relocated package."""

import hashlib
import json
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest


CLI = Path(sys.argv.pop(1)).resolve()
FIXTURES = Path(__file__).resolve().parents[3] / "unittests"
CIL = FIXTURES / "Inputs/cil"
OBJECT = FIXTURES / "types/fixtures/dwarf_types.clang.o"
ELF = FIXTURES / "Inputs/source-patch/neverc-linux/x64/original-callback.elf"

# Two exported functions, add and sub, sharing one type.
MODULE = bytes.fromhex(
    "0061736d01000000 01070160027f7f017f 0303020000 "
    "070d02036164640000037375620001 0a11020700200020016a0b0700200020016b0b"
)


class UnifiedCLI(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory(prefix="neverd cli ")
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.output = self.root / "out file"

    def cli(self, *args, status=0):
        proc = subprocess.run([str(CLI), *map(str, args)], cwd=self.root,
                              capture_output=True, timeout=45, text=True, encoding="utf-8")
        self.assertEqual(proc.returncode, status,
                         f"{args}: {proc.stderr[:1000]} {proc.stdout[:300]}")
        return proc

    def test_command_help_and_option_isolation(self):
        commands = {
            "wasm": ["--inventory", "--function", "--json"],
            "cil": ["--reference", "--json"],
            "bytecode": ["--profile", "--functions", "--llvm", "--check", "--json"],
            "bytecode-observe": ["--annotate-c"],
            "sigmaker": ["--verify", "--machine", "--references"],
            "bench": ["--decode-only", "--out-dir", "--max-func"],
            "emulate": ["--options-file", "--profile"],
        }
        top = self.cli("--help").stdout
        for command, flags in commands.items():
            with self.subTest(command=command):
                self.assertRegex(top, rf"(?m)^\s*{command}\s+-")
                help_text = self.cli(command, "--help").stdout
                for flag in flags:
                    self.assertIn(flag, help_text)
        self.assertNotIn("--options-file", self.cli("bytecode", "--help").stdout)
        self.assertNotIn("--verify", self.cli("wasm", "--help").stdout)
        self.assertNotIn("--annotate-c", self.cli("cil", "--help").stdout)
        self.assertIn("usage: neverd bytecode-observe",
                      self.cli("bytecode-observe", status=2).stderr)

    def test_bundled_examples_use_installed_commands_and_flags(self):
        # Check the *staged* copy. Never execute code or arguments from Markdown.
        bundle = CLI.parent / "skills/neverd-cli"
        self.assertTrue((bundle / "SKILL.md").is_file())
        top = self.cli("--help").stdout
        commands = set(re.findall(r"(?m)^\s*([a-z][a-z0-9-]*)\s+- ", top))
        flags = {}
        for reference in (bundle / "references").glob("*.md"):
            for line in reference.read_text(encoding="utf-8").splitlines():
                if not line.startswith("neverd "):
                    continue
                with self.subTest(reference=reference.name, example=line):
                    _, command, *args = shlex.split(line)
                    if command not in flags:
                        self.assertIn(command, commands)
                        usage = self.cli(command, "--help").stdout
                        flags[command] = set(re.findall(r"(?m)^\s*(--[\w-]+)", usage))
                    for arg in args:
                        if arg.startswith("--"):
                            self.assertIn(arg.partition("=")[0], flags[command])
        self.assertTrue({"wasm", "cil", "bytecode", "web"} <= flags.keys())

    def test_wasm_inventory_selection_and_output(self):
        module = self.root / "math.wasm"
        module.write_bytes(MODULE)
        inventory = json.loads(self.cli("wasm", module, "--inventory").stdout)
        self.assertNotIn("source", inventory)
        self.assertEqual([(f["index"], f["name"]) for f in inventory["functions"]],
                         [(0, "add"), (1, "sub")])
        report = json.loads(self.cli("wasm", module, "--json", "--function=add").stdout)
        self.assertTrue(report["ok"])
        self.assertFalse(report["functions"][1]["selected"])
        self.assertIn("int32_t add(", report["source"])
        self.assertNotIn("int32_t sub(", report["source"])
        whole = self.cli("wasm", module, "-o", "-").stdout
        self.assertIn("int32_t sub(", whole)
        self.assertEqual(self.cli("wasm", module, "--function", "add",
                                  "--function", "1", "-o", self.output).stdout, "")
        self.assertEqual(self.output.read_text(), whole)
        for flags in [("--function", "absent"), ("--function", "0", "--inventory")]:
            self.cli("wasm", module, *flags, "-o", self.output, status=1)
            self.assertEqual(self.output.read_text(), whole)

    def test_wasm_partial_keeps_reason_and_valid_function(self):
        module = self.root / "partial.wasm"
        module.write_bytes(MODULE[:-2] + b"\xff\x0b")
        report = json.loads(self.cli("wasm", module, "--json").stdout)
        self.assertTrue(report["ok"])
        refusal = report["functions"][1]["refusal"]
        self.assertTrue(refusal)
        text = self.cli("wasm", module).stdout
        self.assertIn("neverd.not-decompiled: sub (function 1, code at file offset", text)
        self.assertIn(refusal, text)
        self.assertIn("int32_t add(", text)
        self.assertNotIn("int32_t sub(", text)

    def test_cil_partial_and_reference_directories(self):
        methods = CIL / "Methods.dll"
        text = self.cli("cil", methods).stdout
        self.assertIn("int32_t L__Add(", text)
        self.assertIn("neverd.not-decompiled: L__Guarded (L::Guarded, token 0x06", text)
        refs = CIL / "references"
        assembly = refs / "Uses.dll"
        report = json.loads(self.cli("cil", assembly, "--json").stdout)
        up = next(m for m in report["methods"] if m["full_name"] == "U::Up")
        self.assertTrue(up["has_body"])
        self.assertIn("another assembly", up["refusal"])
        self.cli("cil", assembly, "--reference", self.root, "--reference", refs,
                 "--json", "-o", self.output)
        resolved = json.loads(self.output.read_bytes())
        self.assertIn("uint8_t U__Up(uint8_t a0)", resolved["source"])
        self.assertNotIn("refusal", next(m for m in resolved["methods"]
                                         if m["token"] == up["token"]))

    def test_bytecode_check_source_and_observations(self):
        code = self.root / "input.bin"
        code.write_bytes(b"\xe7")
        profile = self.root / "profile.json"
        profile.write_text(json.dumps({
            "version": 1, "register_bytes": 8, "byte_order": "little",
            "encodings": [{"size": 1, "match": [{"offset": 0, "value": 231}],
                           "operations": [{"op": "RETURN", "inputs": []}]}],
        }))
        ranges = self.root / "ranges.json"
        ranges.write_text('[{"entry":0,"end":1,"name":"example"}]')
        inputs = self.root / "inputs.json"
        inputs.write_text("{}")
        args = ("bytecode", code, "--profile", profile, "--functions", ranges)
        self.assertEqual(self.cli(*args, "--check").stdout, "")
        checked = json.loads(self.cli(*args, "--check", "--json").stdout)
        self.assertEqual(checked["decoded_bytes"], 1)
        self.assertEqual(checked["scope"], "cfg")
        self.assertEqual(checked["source"], "")
        self.assertIn("example(", self.cli(*args).stdout)
        self.cli(*args, "--llvm", "--json", "-o", self.output)
        self.assertIn("example(", json.loads(self.output.read_bytes())["source"])
        report = self.root / "observations.json"
        self.cli("bytecode-observe", code, profile, ranges, inputs, report)
        observations = json.loads(report.read_bytes())
        self.assertEqual(observations["input_sha256"], hashlib.sha256(code.read_bytes()).hexdigest())
        self.assertEqual(observations["functions"][0]["name"], "example")
        self.cli("bytecode-observe", "--annotate-c", code, report, status=2)

    def test_sigmaker_generates_and_verifies_the_same_patterns(self):
        args = ("sigmaker", OBJECT, "--machine", "x64", "--tail", "65535")
        generated = self.cli(*args, "--name=sample", "-o", self.output)
        self.assertIn("sample:", generated.stdout)
        self.assertIn("signatures", generated.stdout)
        self.assertIn("use", self.output.read_text())
        self.assertRegex(self.cli("sigmaker", "--verify", self.output).stdout, r": [1-9]\d* modules")
        self.assertEqual(self.cli(*args, "-o", "-").stdout, self.output.read_text())
        self.cli("sigmaker", "--verify", "missing.pat", status=1)

    def test_bench_writes_named_reports_including_relative_input(self):
        shutil.copyfile(ELF, self.root / "sample.elf")
        self.cli("bench", "sample.elf", "--decode-only", "-q")
        decode = json.loads((self.root / "sample.nd.decode.json").read_bytes())
        self.assertGreater(decode["exec_bytes"], 0)
        self.assertFalse((self.root / "sample.nd.bench.json").exists())
        out = self.root / "bench results"
        self.cli("bench", "sample.elf", "--max-func=1", "-q", "--out-dir", out)
        for suffix in ("bench", "imports", "strings", "decode"):
            json.loads((out / f"sample.nd.{suffix}.json").read_bytes())
        self.cli("bench", "sample.elf", "--decode-only", "--out-dir", "sample.elf", status=1)
        self.cli("bench", "sample.elf", "--max-func=2147483648", status=1)

    def test_rejected_input_keeps_previous_output_and_discards_temporary(self):
        bad = self.root / "invalid"
        bad.write_bytes(b"not an object")
        self.output.write_bytes(b"keep")
        for command in ("cil", "wasm", "sigmaker"):
            with self.subTest(command=command):
                self.cli(command, bad, "-o", self.output, status=1)
                self.assertEqual(self.output.read_bytes(), b"keep")
        # A late failure after the first object has already produced output.
        self.cli("sigmaker", OBJECT, bad, "-o", self.output, status=1)
        self.assertEqual(self.output.read_bytes(), b"keep")
        self.assertFalse(list(self.root.glob("*.tmp")))
        self.cli("cil", CIL / "Methods.dll", "-o", self.root / "missing" / "out", status=1)

    def test_process_request_validation_precedes_guest_execution(self):
        request = self.root / "options file.json"
        request.write_bytes(b"{}\x00junk")
        self.output.write_bytes(b"keep")
        args = ("emulate", "no-guest", "--profile=linux-elf64-v1",
                "--options-file", request, "-o", self.output)
        self.assertIn("embedded NUL", self.cli(*args, status=1).stderr)
        self.assertIn("--options-file", self.cli(*args, "--options={}", status=1).stderr)
        request.unlink()
        self.assertIn(request.name, self.cli(*args, status=1).stderr)
        self.assertEqual(self.output.read_bytes(), b"keep")


if __name__ == "__main__":
    unittest.main()
