"""Exercise the staged SDK, the real processor host and both C backends."""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


class ArchitectureCLITests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cli = Path(os.environ["NEVERD_TEST_CLI"]).resolve(strict=True)
        cls.sdk = Path(os.environ.get("NEVERD_TEST_PYTHON_SDK", cls.cli.parent / "sdk/python"))
        cls.bundle = cls.sdk.parents[1] / "plugins/architectures/zenella"
        cls.tiny = cls.sdk / "examples/tiny_arch.py"
        temporary = tempfile.TemporaryDirectory(prefix="neverd architecture ")
        cls.addClassCleanup(temporary.cleanup)
        cls.root = Path(temporary.name)
        cls.sample = cls.root / "synthetic zen2.bin"
        subprocess.run([sys.executable, str(cls.bundle / "architecture_demo.py"),
                        str(cls.sample)], check=True)
        cls.original = cls.sample.read_bytes()

    def invoke(self, *args, plugin=None, success=True):
        environment = os.environ.copy()
        environment.pop("PYTHONPATH", None)
        environment["NEVERD_PLUGIN_PATH"] = str(self.root)
        selection = [] if plugin is None else ["--plugin", str(plugin)]
        result = subprocess.run([str(self.cli), "arch", *selection, *map(str, args)],
                                env=environment, cwd=self.root,
                                capture_output=True, text=True, encoding="utf-8", timeout=25)
        self.assertEqual(result.returncode == 0, success, result.stderr or result.stdout[:500])
        self.assertEqual(self.sample.read_bytes(), self.original)
        return result

    def report(self, view, *args, **kwargs):
        result = self.invoke("--view", view, "--json", *args, **kwargs)
        report = json.loads(result.stdout)
        self.assertEqual(report["schemaVersion"], 1)
        self.assertTrue(report["ok"])
        return report

    def test_official_default_ignores_other_files(self):
        marker = self.root / "not-official"
        for relative in ("zenella.py", "plugins/architectures/zenella/zenella.py",
                         "decoder/__init__.py"):
            path = self.root / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(f"from pathlib import Path\nPath({str(marker)!r}).touch()\n",
                            encoding="utf-8")
        default = self.invoke("--list").stdout
        self.assertIn("amd_zen2_ucode", default)
        self.assertEqual(self.invoke("--list", plugin=self.bundle / "zenella.py").stdout, default)
        self.assertFalse(marker.exists())
        self.invoke("--plugin=", "--list", success=False)

    def test_independent_external_plugin_no_discovery_or_binary_loader(self):
        sentinel = self.root / "not-loaded"
        (self.root / "sibling.py").write_text(
            f"from pathlib import Path\nPath({str(sentinel)!r}).touch()\n", encoding="utf-8")
        plugin = self.root / "my processor.py"
        shutil.copyfile(self.tiny, plugin)
        tiny_input = self.root / "tiny data"
        tiny_input.write_bytes(bytes.fromhex("10 29 20 01 ff cc"))
        self.assertIn("tiny8", self.invoke("--list", plugin=plugin).stdout)
        source = self.invoke(tiny_input, plugin=plugin).stdout
        self.assertIn("tiny_main(", source)
        self.assertIn("state->acc", source)
        self.assertNotIn("#include", source)
        checked = self.report("check", tiny_input, plugin=plugin)
        self.assertEqual((checked["decoded_bytes"], checked["decoded_instructions"]), (5, 3))
        self.assertIn("1 function, 1 block, 3 instructions", checked["text"])
        # The unknown trailing byte is unreachable but cannot be linearly listed.
        refused = self.invoke("--view", "disasm", tiny_input, plugin=plugin, success=False)
        self.assertIn("0x5: unknown opcode", refused.stderr)
        self.assertFalse(sentinel.exists())

    def test_profile_list_offset_entry_and_both_disassembly_modes(self):
        listing = json.loads(self.invoke("--list", "--json").stdout)
        self.assertEqual([row["name"] for row in listing["architectures"]],
                         ["amd_zen1_ucode", "amd_zen2_ucode", "amd_zen5_ucode", "amd_prezen_ucode"])
        wrapped = self.root / "container.bin"
        wrapped.write_bytes(b"prefix" + self.original + b"trailer")
        info = self.report("info", "--offset", "0x6", "--arch", "amd_zen2_ucode", wrapped)
        self.assertEqual(info["metadata"]["packages"], 64)
        self.assertEqual((info["offset"], info["base"], info["end"]), (6, 0x380, 0xc80))
        self.assertEqual(info["regions"][-1]["offset"], 6 + 0x380)
        disasm = self.report("disasm", self.sample)
        self.assertEqual(len(disasm["instructions"]), 320)
        self.assertEqual(disasm["instructions"][0]["text"], "mov.q rcx, rax")
        self.assertIn("unknown opcode", disasm["text"])
        low = self.report("lowir", self.sample)
        self.assertEqual(len(low["instructions"]), 10)
        self.assertEqual(low["instructions"][2]["operations"][-1]["op"], "COND_BR")
        self.assertIn("uc_zf", low["text"])
        second = self.report("check", "--offset=6", "--entry=0x3a4", wrapped)
        self.assertEqual((second["decoded_bytes"], second["blocks"]), (36, 1))

    def test_bundled_reports_with_no_binary_ninja_or_source_checkout(self):
        listing = self.invoke("--view", "plugin:listing", self.sample).stdout
        self.assertEqual(listing.count(".match_reg "), 44)
        fixture = self.root / "zen5.bin"
        subprocess.run([sys.executable, str(self.bundle / "architecture_demo.py"),
                        "--profile", "zen5", str(fixture)], check=True)
        flow = self.report("plugin:flow-detail", "--arch", "amd_zen5_ucode:base=none", fixture)
        self.assertEqual(flow["data"]["flow_chains"][0]["quads"], [0, 1])
        self.assertIsNone(flow["data"]["flow_patch_base"])
        self.invoke("--view", "cfg", fixture, success=False)

    def test_new_processor_created_after_build_can_choose_its_own_isa(self):
        plugin = self.root / "outside_sdk.py"
        plugin.write_text("""
from neverd_plugin import (Architecture, ArchitectureImage, ArchitecturePlugin,
                           Instruction, Plugin, PluginType, Register)
from neverd_plugin.architecture import const, op

PORT = Register("port", 4, 2)
ISA = Architecture("lab.big16", (PORT,), byte_order="big")

def decode(window, pc):
    value = int.from_bytes(window[:2], "big")
    return Instruction(2, f"publish {value}", (
        op("COPY", const(value, 2), out=PORT), op("RETURN")))

@Plugin(name="Out of tree", version="1.0.0", type=PluginType.PROCESSOR)
class Processor(ArchitecturePlugin):
    architectures = (ISA,)

    def load(self, data, architecture):
        return ArchitectureImage(ISA, data, decode, base=0xffff000000001010)
""", encoding="utf-8")
        data = self.root / "publish.bin"
        data.write_bytes(b"\x12\x34")
        result = self.report("report", "--arch=lab.big16", "--entry=0xffff000000001010", data,
                             plugin=plugin)
        self.assertEqual(result["cfg"][0]["start"], 0xffff000000001010)
        self.assertEqual(result["instructions"][0]["text"], "publish 4660")
        self.assertIn("state->port", result["text"])

    def test_pseudocode_and_control_flow_share_one_reachable_decode(self):
        report = self.report("report", self.sample)
        self.assertEqual(report["architecture"], "amd_zen2_ucode")
        self.assertEqual(report["input_bytes"], 2304)
        self.assertEqual((report["functions"], report["blocks"], report["decoded_instructions"],
                          report["decoded_bytes"]), (1, 3, 10, 72))
        self.assertEqual(report["scope"], "pseudocode")
        self.assertEqual(report["cfg"], [
            dict(function=0x380, start=0x380, end=0x398, successors=[0x3a4, 0x398]),
            dict(function=0x380, start=0x398, end=0x3a4, successors=[]),
            dict(function=0x380, start=0x3a4, end=0x3c8, successors=[]),
        ])
        self.assertEqual(self.report("cfg", self.sample)["cfg"], report["cfg"])
        self.assertEqual(report["xrefs"], [
            {"from": 0x390, "to": 0x3a4, "kind": "COND_BR", "label": "uc_1fc1"}])
        self.assertEqual(self.report("xrefs", self.sample)["xrefs"], report["xrefs"])
        self.assertEqual(len(report["instructions"]), 10)
        for expected in ("uc_1fc0(", "state->rax", "state->rcx", "state->rdx", "state->uc_zf", "if ("):
            self.assertIn(expected, report["text"])
        self.assertNotIn("#include", report["text"])
        self.assertEqual(self.invoke(self.sample).stdout.strip(), report["text"].strip())

    def test_invalid_selections_and_unsupported_ops_never_publish_partial_files(self):
        out = self.root / "not created.c"
        for args in (("--list", self.sample), ("--list", "--view", "info"),
                     ("--arch", "no_such_cpu", self.sample), ("--view", "bad", self.sample),
                     ("--optimize", self.sample), ("--offset=0xc80", self.sample),
                     ("--entry=0x381", self.sample), ("--entry=0xc80", self.sample), ()):
            with self.subTest(args=args):
                self.invoke("-o", out, *args, success=False)
                self.assertFalse(out.exists())
        bad = self.invoke("--entry", "0x3c8", "--json", "-o", out, self.sample, success=False)
        refusal = json.loads(bad.stdout)
        self.assertFalse(refusal["ok"])
        self.assertNotIn("text", refusal)
        self.assertIn("0x3c8", refusal["error"])
        self.assertFalse(out.exists())
        self.invoke("--view", "check", "-o", out, self.sample)
        original = out.read_bytes()
        self.assertIn(b"72/2304 reachable bytes", original)
        self.invoke("-o", out, self.sample, success=False)
        self.assertEqual(out.read_bytes(), original)

    @unittest.skipUnless(shutil.which("clang") or shutil.which("gcc"), "requires a C compiler")
    def test_both_c_backends_execute_only_the_synthetic_state_fixture(self):
        compiler = shutil.which("clang") or shutil.which("gcc")
        driver = r"""
#include <string.h>
int main(void) {
    const uint64_t inputs[] = {0, 41, 42, 43, UINT64_MAX};
    for (unsigned i = 0; i != sizeof(inputs) / sizeof(*inputs); ++i) {
        uint8_t bytes[394], expected[394];
        uint64_t a = inputs[i], c = a == 42 ? (a ^ 0x55) : (a + 1), d = a - 42;
        memset(bytes, 0xa5, sizeof bytes);
        memcpy(bytes + 1 + 128, &a, sizeof a);
        memcpy(expected, bytes, sizeof bytes);
        memcpy(expected + 1 + 136, &c, sizeof c);
        memcpy(expected + 1 + 144, &d, sizeof d);
        expected[1 + 304] = a == 42;
        if (uc_1fc0(bytes + 1) != 0 || memcmp(bytes, expected, sizeof bytes))
            return i + 1;
    }
    return 0;
}
"""
        for view, flags in (("highc", ()), ("llvmc", ()), ("llvmc", ("--optimize",))):
            with self.subTest(view=view, flags=flags):
                source = self.invoke("--view", view, *flags, self.sample).stdout
                self.assertIn("#include", source)
                program = self.root / "driver.c"
                program.write_text(source + driver, encoding="utf-8")
                binary = self.root / ("driver.exe" if os.name == "nt" else "driver")
                result = subprocess.run([compiler, "-std=gnu11", "-O2", "-fwrapv", str(program),
                                         "-o", str(binary)], capture_output=True, timeout=20)
                self.assertEqual(result.returncode, 0, result.stderr)
                subprocess.run([str(binary)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
