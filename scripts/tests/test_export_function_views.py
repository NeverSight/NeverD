"""Anonymous native-function views and strict per-view publication checks."""

import os
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import Mock

from scripts import export_function_views as views
from scripts import function_corpus as fc
from scripts.prepare_source_dialect_corpus import native_elf


def page(offset=0, total=2, **changes):
    end = offset + 1
    return dict(dict(schema_version=1, address="0x10", representation="c",
                     mapping_status="instruction_anchors", provenance_complete=False,
                     complete=end == total, offset=offset, byte_offset=offset * 3,
                     next_offset=end if end != total else None, total_lines=total,
                     text="λ\n", rows=[dict(line=offset, addresses=[])]), **changes)


class PageTests(unittest.TestCase):
    def test_inconsistent_or_stalled_pages_are_rejected(self):
        for changes in (dict(address="0x20"), dict(offset=1), dict(schema_version=2),
                        dict(representation="med"), dict(next_offset=0),
                        dict(next_offset=2), dict(complete=True), dict(rows=[]),
                        dict(byte_offset=1), dict(rows=[dict(line=1, addresses=[])])):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                image = Mock()
                image.ir_view.return_value = page(**changes)
                views.rendered(image, 16, "c", 1, {})
        for changes in (dict(total=3), dict(partial=True), dict(left_out="omitted"),
                        dict(variable_snapshot="other"), dict(byte_offset=2)):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                image = Mock()
                image.ir_view.side_effect = [page(), page(1, **changes)]
                views.rendered(image, 16, "c", 1, {})

    def test_incomplete_or_unsupported_is_not_published(self):
        for change, reason in ((dict(partial=True), "partial"),
                               (dict(left_out="omitted"), "left_out"),
                               (dict(mapping_status="unsupported_architecture"),
                                "unsupported_architecture")):
            image = Mock()
            image.ir_view.return_value = page(total=1, **change)
            status = {}
            self.assertIsNone(views.rendered(image, 16, "c", 1, status))
            self.assertEqual(status["reason"], reason)
        image.ir_view.side_effect = [page(), page(1)]
        self.assertEqual(views.rendered(image, 16, "c", 1, {}), "λ\nλ\n")

    def test_bad_instruction_cursor_missing_lift_or_cross_page_drift(self):
        row = dict(addr="0x10", bytes="c3", size=1, mnemonic="ret", op_str="")
        first = dict(instructions=[row], lift_complete=True, next_address="0x12")
        for changes in (dict(next_address="0x10"), dict(lift_complete=None),
                        dict(instructions=[])):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                image = Mock()
                image.function_disasm.return_value = dict(first, **changes)
                views.recovered(image, 16, 1, {})
        for addr, lift in (("0x13", True), ("0x12", False)):
            image = Mock()
            image.function_disasm.side_effect = [
                first, dict(instructions=[dict(row, addr=addr)],
                            lift_complete=lift, next_address=None)]
            with self.assertRaises(ValueError):
                views.recovered(image, 16, 1, {})


class InputTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.inputs = self.root / "inputs"
        self.inputs.mkdir()

    def fixture(self, arm=False, partial=False):
        data, entry = native_elf(arm)
        if partial:
            code = bytes.fromhex("89f0f2f00fc107b82a000000c3")
            data = bytearray(data[:120] + code)
            struct.pack_into("<QQ", data, 96, len(data), len(data))
        binary = self.inputs / "image"
        binary.write_bytes(data)
        digest = fc.digest(binary)
        binary.rename(self.inputs / (digest + ".elf"))
        return dict(instance_id=fc.identity(digest, entry), binary_sha256=digest,
                    arch="aarch64" if arm else "x86_64", entry=entry)

    def seal(self, *rows):
        fc.write_rows(self.inputs / "instances.jsonl", rows)
        fc.seal(self.inputs, "inputs")

    def test_label_or_non_digest_path_is_not_input(self):
        row = self.fixture()
        for change in (dict(source="leaked"), dict(binary_sha256="../truth/x"),
                       dict(entry=True), dict(arch="unsupported")):
            with self.subTest(change=change), self.assertRaises(ValueError):
                views.validate_instance(dict(row, **change))

    def test_mock_indirect_flow_and_analysis_only_never_fall_back_to_fast(self):
        for analysis, flow, lift in ((True, "ret", True), (False, "ijump", True),
                                     (False, "ret", False), (None, "ret", True)):
            with self.subTest(analysis=analysis, flow=flow, lift=lift):
                image = Mock(last_error="")
                image.function_at.return_value.address = 16
                row = dict(addr="0x10", bytes="c3", size=1, mnemonic="ret",
                           op_str="", flow=flow)
                image.function_disasm.return_value = dict(
                    instructions=[row], lift_complete=lift, next_address=None)
                image.instruction_ir.return_value = dict(
                    schema_version=1, function="0x10", address="0x10",
                    architecture="x86_64", lift_complete=lift, analysis_only=analysis,
                    occurrences=[dict(row, operations=[])])
                image.cfg.return_value = dict(entry="0x10", nodes=[dict(id=0)], edges=[])
                image.xrefs_to.return_value = image.xrefs_from.return_value = []
                image.ir_view.side_effect = lambda _, rep, *args: page(
                    total=1, representation=rep)
                result = views.collect(image, dict(entry=16, arch="x86_64",
                                                   instance_id="id"), 1, fast_image=image)
                self.assertEqual(result["fast"], "λ\n")
                for key in ("asm", "asm_ir", "highc", "llvmc"):
                    self.assertIsNone(result[key])
                    self.assertTrue(result["status"][key]["reason"])

    @unittest.skipUnless(os.getenv("NEVERD_TEST_LIBNEVERD"), "libneverd not configured")
    def test_real_pagination_and_isolated_projections(self):
        self.seal(self.fixture(), self.fixture(arm=True), self.fixture(partial=True))
        library = Path(os.environ["NEVERD_TEST_LIBNEVERD"])
        runs = []
        for size in (1, 64):
            output = self.root / str(size)
            views.export(self.inputs, library, output, size)
            receipt = fc.verify_stage(output, "views")
            self.assertEqual(receipt["inputs_sha256"], fc.digest(self.inputs / "manifest.json"))
            runs.append(fc.read_rows(output / "views.jsonl"))
        self.assertEqual(len(runs[0]), 3)
        for first, second in zip(*runs, strict=True):
            for key in first.keys() - {"status"}:
                self.assertEqual(first[key], second[key], key)
        for result in runs[0][:2]:
            self.assertIsNotNone(result["highc"])
            self.assertIsNotNone(result["llvmc"])
            self.assertIn("mov", result["asm"])
            self.assertNotIn("return", result["asm"])
            self.assertNotIn("MedIR", result["asm"])
            self.assertIn("MedIR", result["asm_ir"])
            self.assertNotIn("#include", result["asm_ir"])
            self.assertNotIn(result["instance_id"], result["asm_ir"])
            self.assertEqual(len(result["instruction_ir"]), 2)
            self.assertTrue(result["cfg"]["nodes"])
            self.assertGreater(result["status"]["highc"]["pages"], 1)
        for key in ("highc", "llvmc"):
            self.assertIsNone(runs[0][2][key])
            self.assertEqual(runs[0][2]["status"][key]["reason"], "partial")
            self.assertTrue(runs[0][2]["status"][key]["complete"])
        with self.assertRaises(FileExistsError):
            views.export(self.inputs, library, output, size)
