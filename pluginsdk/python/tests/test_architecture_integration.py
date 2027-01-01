"""The author API uses the shared decoder even outside the embedded host."""
from __future__ import annotations

import ctypes
import os
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from examples.tiny_arch import TinyPlugin
from plugins.architectures.zenella.zenella import Zenella
from plugins.architectures.zenella.architecture_demo import zen2_example
from neverd_plugin import (
    Architecture, ArchitectureImage, ArchitecturePlugin, FunctionRange, Instruction,
    NeverDError, Register,
)
from neverd_plugin.architecture import const, op
from neverd_plugin.ffi import HostAPI


@unittest.skipUnless(os.environ.get("NEVERD_TEST_LIBNEVERD"), "requires libneverd")
class ArchitectureIntegrationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        path = Path(os.environ["NEVERD_TEST_LIBNEVERD"]).resolve(strict=True)
        if hasattr(os, "add_dll_directory"):
            cls.addClassCleanup(os.add_dll_directory(str(path.parent)).close)
        cls.api = HostAPI(ctypes.CDLL(str(path)))

    def test_big_endian_instruction_at_unsigned_pc_with_nonzero_register_offset(self):
        base = 0xffff000000001010
        reg = Register("status", 8, 2)
        isa = Architecture("test.be16", (reg,), byte_order="big")
        visited = []

        class BigEndian(ArchitecturePlugin):
            architectures = (isa,)

            def load(self, data, architecture):
                def decode(window, pc):
                    visited.append(pc)
                    if pc == base:
                        value = int.from_bytes(window[:2], "big")
                        return Instruction(2, "set status", (op("COPY", const(value, 2), out=reg),))
                    if pc == base + 2:
                        return Instruction(1, "jump", (op("BRANCH", const(base + 4)),))
                    if pc == base + 4:
                        return Instruction(1, "ret", (op("RETURN"),))
                    raise ValueError("unreachable")

                return ArchitectureImage(isa, data, decode, base=base)

        data = b"\x12\x34\x80\x00\xff"
        report = BigEndian().analyze(data, view="report", api=self.api)
        self.assertEqual(visited, [base, base + 2, base + 4])
        self.assertEqual(report["decoded_bytes"], 4)
        self.assertEqual(report["cfg"], [
            dict(function=base, start=base, end=base + 3, successors=(base + 4,)),
            dict(function=base, start=base + 4, end=base + 5, successors=()),
        ])
        self.assertIn("state->status", report["text"])
        low = BigEndian().analyze(data, view="lowir", api=self.api)
        self.assertEqual(low["instructions"][0]["operations"][0]["inputs"][0]["value"],
                         {"addend": 0x1234})

    def test_call_binding_selection_preserves_declared_functions(self):
        isa = Architecture("test.calls", (Register("acc", 0, 1),))
        service = 0xffff000000000800

        class Calls(ArchitecturePlugin):
            architectures = (isa,)

            def load(self, data, architecture):
                def decode(window, pc):
                    if pc == 0:
                        return Instruction(1, "call work", (op("CALL", const(2)),))
                    if pc == 2:
                        return Instruction(1, "call service", (op("CALL", const(service)),))
                    return Instruction(1, "ret", (op("RETURN"),))

                return ArchitectureImage(
                    isa, data, decode,
                    functions=(FunctionRange(0, 2, "caller"), FunctionRange(2, 4, "work")),
                    bindings={service: "service"})

        data = b"\x01\xff\x02\xff"
        report = Calls().analyze(data, view="report", api=self.api)
        self.assertEqual(report["functions"], 2)
        self.assertEqual(report["xrefs"], [
            {"from": 0, "to": 2, "kind": "CALL", "label": "work"},
            {"from": 2, "to": service, "kind": "CALL", "label": "service"}])
        self.assertEqual([block["function"] for block in report["cfg"]], [0, 0, 2, 2])
        for name in ("caller", "work", "service"):
            self.assertIn(name + "(", report["text"])
        only_caller = Calls().analyze(data, entry=0, api=self.api)
        self.assertEqual(only_caller["functions"], 1)
        self.assertIn("work(", only_caller["text"])
        self.assertNotIn("service(", only_caller["text"])
        with self.assertRaisesRegex(ValueError, "no declared function"):
            Calls().analyze(data, entry=1, api=self.api)

    def test_control_edges_are_validated_by_neverd_not_the_linear_listing(self):
        plugin = TinyPlugin()
        with self.assertRaisesRegex(NeverDError, "overlap"):
            plugin.analyze(b"\x10\xff\x30\x01\xff", view="cfg", api=self.api)
        with self.assertRaisesRegex(NeverDError, "control flow leaves the declared function"):
            plugin.analyze(b"\x30\x09\xff", view="lowir", api=self.api)
        with self.assertRaisesRegex(ValueError, "unknown opcode"):
            plugin.analyze(b"\xcc", view="check", api=self.api)

    def test_reachable_unsupported_forms_stop_before_source(self):
        zen = Zenella()
        data = zen2_example()
        for view in ("check", "lowir", "report", "highc", "llvmc"):
            with self.assertRaisesRegex(ValueError, "0x3c8: .*unknown opcode"):
                zen.analyze(data, view=view, entry=0x3c8, api=self.api)

    def test_shared_entry_backward_branch_uses_real_pcs_and_entry_first(self):
        data = bytearray(zen2_example())
        data[0x390:0x398] = data[0x3ac:0x3b4]  # remove the forward edge
        data[0x3c4:0x3c8] = (0x21fc0).to_bytes(4, "little")
        report = Zenella().analyze(bytes(data), entry=0x3a4, view="report", api=self.api)
        self.assertEqual([b["start"] for b in report["cfg"]], [0x3a4, 0x380])
        self.assertEqual(report["cfg"][0]["successors"], (0x380,))
        self.assertIn("uc_1fc1(", report["text"])

    def test_zenella_condition_mux_and_register_counts(self):
        for opcode in (0x40, 0x42, 0x44, 0x48, 0x4a, 0x4c, 0x4e, *range(0x92, 0x9d), 0x9e):
            word = (opcode << 47) | (7 << 42) | (18 << 31) | (16 << 26) | (17 << 21)
            data = bytearray(zen2_example())
            data[0x3a4:0x3ac] = word.to_bytes(8, "little")
            with self.subTest(opcode=hex(opcode)):
                result = Zenella().analyze(bytes(data), entry=0x3a4, view="lowir", api=self.api)
                self.assertIn("SELECT", result["text"])
                self.assertEqual(result["decoded_bytes"], 36)

    def test_native_validator_accepts_the_modeled_scalar_forms_and_flags(self):
        zen = Zenella()
        demo = zen2_example()
        # A single replacement in the second package avoids dependencies on
        # the order in which the predecessor and its successors get visited.
        for code in (0, 1, 3, 7):
            for opcode in (0x20, 0x40, 0x42, 0x44, 0x48, 0x4a, 0x4c, 0x4e,
                           0x50, 0x52, 0x5d, 0x5f, 0x60, 0x90, 0x91, 0xa0, 0xb0, 0xb5, 0xbe):
                word = (opcode << 47) | (code << 42) | (1 << 39) | (16 << 31) | (16 << 26) | (1 << 19) | 3
                if opcode in (0x20, 0x50, 0x52, 0x5d, 0x5f):
                    word |= 1 << 40
                if opcode in (0x44, 0x4c, 0x52, 0x5d):
                    word |= 1 << 38
                data = demo[:0x3a4] + word.to_bytes(8, "little") + demo[0x3ac:]
                with self.subTest(code=code, opcode=hex(opcode)):
                    result = zen.analyze(data, entry=0x3a4, view="check", api=self.api)
                    self.assertEqual(result["decoded_bytes"], 36)


if __name__ == "__main__":
    unittest.main()
