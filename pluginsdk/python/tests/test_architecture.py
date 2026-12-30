"""Authoring and wire contracts, independent of a platform build."""

from __future__ import annotations

import json
import unittest

from examples.tiny_arch import ACC, TINY, TinyPlugin
from neverd_plugin import (
    Architecture, ArchitectureImage, ArchitecturePlugin, FileRegion, Instruction, Register,
    _architecture_request,
)
from neverd_plugin.architecture import const, op, temp


class ArchitectureTests(unittest.TestCase):
    def test_layout_and_operand_grammar(self):
        reg = Register("word", 8, 8)
        self.assertEqual(Architecture("6502").name, "6502")
        self.assertEqual(Architecture("example.isa", (ACC, reg)).register_bytes, 16)
        wire = op("INT_ADD", reg.view(2, 4), const(65535, 2), out=temp(1, 2)).as_dict()
        self.assertEqual(wire, {"op": "INT_ADD", "inputs": [
            {"space": "reg", "size": 2, "value": {"addend": 12}},
            {"space": "const", "size": 2, "value": {"addend": 65535}},
        ], "output": {"space": "temp", "size": 2, "value": {"addend": 1}}})
        for bad in (lambda: reg.view(4, 5), lambda: reg.view(3),
                    lambda: const(-1), lambda: const(256, 1), lambda: const(True, 1),
                    lambda: reg.view(1, True), lambda: Architecture("cpu", (Register("r", 0, True),)),
                    lambda: Architecture("bad name", (reg,)),
                    lambda: Architecture("cpu", (reg, ACC)),
                    lambda: Architecture("cpu", (reg, Register("word", 16, 1))),
                    lambda: Architecture("cpu", (reg, Register("hi", 12, 4))),
                    lambda: Architecture("cpu", (Register("r", 65535, 4),)),
                    lambda: Architecture("cpu", (reg,), byte_order="mixed")):
            with self.assertRaises(ValueError):
                bad()

    def test_known_size_without_semantics_is_not_a_nop(self):
        with self.assertRaises(ValueError):
            Instruction(1, "bad")
        with self.assertRaises(ValueError):
            Instruction(1, "bad", (op("NOP"),), "unmodeled")
        with self.assertRaises(ValueError):
            Instruction(0, "missing", unsupported="unsupported")
        with self.assertRaises(ValueError):
            ArchitectureImage(TINY, b"", lambda data, pc: None)
        with self.assertRaises(ValueError):
            ArchitectureImage(TINY, b"x", lambda data, pc: None, base=(1 << 64) - 1)

    def test_disassembly_is_linear_and_addresses_are_logical(self):
        plugin = TinyPlugin()
        data = b"prefix\x10\x29\x20\x01\xff"
        report = plugin.analyze(data, offset=6, view="disasm")
        self.assertEqual(report["architecture"], "tiny8")
        self.assertEqual([r["address"] for r in report["instructions"]], [0, 2, 4])
        self.assertEqual([r["text"] for r in report["instructions"]],
                         ["mov acc, 41", "add acc, 1", "ret"])
        self.assertEqual(report["instructions"][0]["bytes"], "1029")
        info = plugin.analyze(data, offset=6, view="info")
        self.assertEqual(info["labels"], {"0x0": "tiny_main"})
        self.assertEqual(info["registers"], [{"name": "acc", "offset": 0, "size": 1}])
        report = plugin.analyze(data, offset=6, view="disasm", entry=2)
        self.assertEqual(len(report["instructions"]), 2)
        for sample, reason in ((b"\x10", "0x0: missing"), (b"\xff\xab", "0x1: unknown")):
            with self.assertRaisesRegex(ValueError, reason):
                plugin.analyze(sample, view="disasm")

    def test_loader_must_honor_selection_and_boundaries(self):
        other = Architecture("other", (ACC,))

        class Wrong(ArchitecturePlugin):
            architectures = (TINY, other)

            def load(self, data, architecture):
                return ArchitectureImage(
                    other, data, lambda window, pc: Instruction(2, "word", (op("RETURN"),)))

        with self.assertRaisesRegex(ValueError, "different architecture"):
            Wrong().analyze(b"x", architecture=TINY.name, view="info")
        with self.assertRaisesRegex(ValueError, "truncated"):
            Wrong().analyze(b"x", view="disasm")
        Wrong.architectures = (TINY, TINY)
        with self.assertRaisesRegex(ValueError, "duplicate"):
            Wrong().analyze(view="list")

    def test_host_accepts_only_versioned_options_and_no_api_or_path(self):
        plugin = TinyPlugin()
        for request in (b"[]", b"\xff", b'{"schemaVersion":1,"view":"info"}\x00'):
            result = json.loads(_architecture_request(plugin, b"x", request))
            self.assertFalse(result["ok"])
        for change in ({"schemaVersion": True}, {"schemaVersion": 2}, {"architecture": 42},
                       {"api": {}}, {"path": "/no"}, {"entry": False}, {"view": "unknown"},
                       {"architecture": "x64"}, {"offset": 1}, {"entry": -1},
                       {"optimize": True}, {"optimize": 1}, {"entry": None}):
            request = dict(schemaVersion=1, view="disasm")
            request.update(change)
            result = json.loads(_architecture_request(plugin, b"\xff", json.dumps(request).encode()))
            self.assertFalse(result["ok"], change)
            self.assertIn("error", result)
            self.assertNotIn("text", result)
        result = json.loads(_architecture_request(plugin, b"", b'{"schemaVersion":1,"view":"list"}'))
        self.assertTrue(result["ok"])
        self.assertEqual(result["architectures"][0]["name"], "tiny8")

    def test_regions_must_fit_the_selected_container_without_overlap(self):
        class Mapped(TinyPlugin):
            def load(self, data, architecture):
                return ArchitectureImage(TINY, data, lambda *_: None, regions=self.regions)

        plugin = Mapped()
        header = FileRegion("header", 0, 2, "u16")
        for extra in (FileRegion("overlap", 1, 1, "u8"), FileRegion("empty", 2, 0, "bytes"),
                      FileRegion("past end", 2, 2, "u16")):
            plugin.regions = (header, extra)
            with self.assertRaisesRegex(ValueError, "invalid file region"):
                plugin.analyze(b"abcde", offset=2, view="info")

    def test_probe_requires_positive_identification_and_exact_file_mapping(self):
        self.assertIsNone(TinyPlugin().analyze(b"\xff", view="probe")["match"])

        class Broken(TinyPlugin):
            def probe(self, data):
                return "not_registered"

            def load(self, data, architecture):
                return ArchitectureImage(TINY, data[1:], lambda *_: None,
                                         base=0x1000, file_offset=0)

        with self.assertRaisesRegex(ValueError, "unregistered"):
            Broken().analyze(b"\xff", view="probe")
        with self.assertRaisesRegex(ValueError, "file offset"):
            Broken().analyze(b"prefix\xff", offset=5, view="info")


if __name__ == "__main__":
    unittest.main()
