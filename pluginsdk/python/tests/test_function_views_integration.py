"""Exercise recovered instruction and rendered line cursors on a real loader."""

import ctypes
import os
from pathlib import Path
import struct
import tempfile
import unittest

from neverd_plugin import NeverDError, Session
from neverd_plugin.ffi import HostAPI


class FunctionViewIntegrationTests(unittest.TestCase):
    entry = 0x400078

    def setUp(self):
        library = os.environ.get("NEVERD_TEST_LIBNEVERD")
        if not library:
            self.skipTest("NEVERD_TEST_LIBNEVERD is not configured")
        path = Path(library).resolve(strict=True)
        if hasattr(os, "add_dll_directory"):
            self.addCleanup(os.add_dll_directory(str(path.parent)).close)
        self.host = HostAPI(ctypes.CDLL(str(path)))
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.image = Path(directory.name) / "fixture.elf"

    def open(self, code):
        ident = b"\x7fELF\x02\x01\x01" + bytes(9)
        header = struct.pack("<16sHHIQQQIHHHHHH", ident, 2, 62, 1,
                             self.entry, 64, 0, 0, 64, 56, 1, 64, 0, 0)
        size = 120 + len(code)
        segment = struct.pack("<IIQQQQQQ", 1, 5, 0, 0x400000, 0x400000,
                              size, size, 4096)
        self.image.write_bytes(header + segment + code)
        return Session.open(self.image, host=self.host)

    def test_recovered_pages_exclude_skipped_bytes(self):
        # jmp +2; two unused bytes; mov eax,7; ret
        with self.open(bytes.fromhex("eb029090b807000000c3")) as session:
            full = session.function_disasm(self.entry, 0, 8, options=1)
            first = session.function_disasm(self.entry, 0, 1, options=1)
            cursor = int(first["next_address"], 16)
            tail = session.function_disasm(self.entry, cursor, 8, options=1)
            self.assertEqual(cursor, self.entry + 4)
            self.assertTrue(first["lift_complete"])
            self.assertIsNone(tail["next_address"])
            self.assertEqual(first["instructions"] + tail["instructions"],
                             full["instructions"])
            self.assertEqual([r["mnemonic"] for r in full["instructions"]],
                             ["jmp", "mov", "ret"])
            self.assertEqual(session.disassemble(self.entry + 2, 1)[0]["mnemonic"],
                             "nop")

    def test_ir_page_sizes_preserve_native_text(self):
        with self.open(bytes.fromhex("b807000000c3")) as session:
            for stage in ("low", "med", "high", "c", "llvmc", "fast"):
                with self.subTest(stage=stage):
                    full = session.ir_view(self.entry, stage, 0, 512)
                    self.assertTrue(full["complete"])
                    parts = []
                    for offset in range(full["total_lines"]):
                        page = session.ir_view(self.entry, stage, offset, 1)
                        self.assertEqual(page["rows"], full["rows"][offset:offset+1])
                        parts.append(page["text"])
                    self.assertTrue(parts)
                    self.assertEqual("".join(parts), full["text"])
            with self.assertRaises(NeverDError):
                session.ir_view(self.entry, "low", 0, 0)

    def test_last_partial_page_is_not_a_complete_lift(self):
        # SessionCAPITest.PartialSourceKeepsBothSidesOfAnUnliftedInstruction.
        with self.open(bytes.fromhex("89f0f2f00fc107b82a000000c3")) as session:
            for stage in ("c", "llvmc"):
                first = session.ir_view(self.entry, stage, 0, 1)
                self.assertFalse(first["complete"])
                last = session.ir_view(self.entry, stage, first["next_offset"], 256)
                self.assertTrue(last["complete"])
                self.assertTrue(last["partial"])
                self.assertIsNone(last["next_offset"])
