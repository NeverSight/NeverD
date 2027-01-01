"""Offline fixtures only. No CPU update or Binary Ninja installation required."""
from __future__ import annotations

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from plugins.architectures.zenella.zenella import PREZEN, ZEN1, ZEN2, ZEN5, Zenella
from plugins.architectures.zenella.architecture_demo import prezen_example, zen2_example, zen5_example


def replace(data, offset, value, width):
    return data[:offset] + value.to_bytes(width, "little") + data[offset + width:]


def zen5(selector=0x8015):
    sample = bytearray(0x3820)
    sample[8:10] = sample[0x322:0x324] = selector.to_bytes(2, "little")
    sample[24:26] = b"\x10\xb1"
    sample[0x328:0x32c] = b"\x34\x12\0\0"
    sample[0x3a4:0x3a8] = b"\xab\xcd\0\0"
    start = 0x420 if selector == 0x8015 else 0x418
    sample[start:start + 8] = bytes.fromhex("2a000840891c2800")
    return bytes(sample)


class ZenellaTests(unittest.TestCase):
    def setUp(self):
        self.plugin = Zenella()
        self.sample = zen2_example()

    def test_profiles_register_layout_and_container_offset(self):
        profiles = self.plugin.analyze(view="list")["architectures"]
        self.assertEqual([profile["name"] for profile in profiles],
                         [ZEN1.name, ZEN2.name, ZEN5.name, PREZEN.name])
        sample = replace(self.sample, 0x18, 0x12348001, 4)
        sample = replace(sample, 0x328, (0x1fc1 << 14) | 0x2134, 4)
        info = self.plugin.analyze(b"file" + sample + b"next", view="info", offset=4)
        self.assertEqual(info["architecture"], ZEN1.name)
        self.assertEqual((info["base"], info["end"], info["register_bytes"]), (0x380, 0xc80, 392))
        self.assertEqual(info["metadata"]["processor_signature"], "0x12348001")
        self.assertEqual(info["metadata"]["matches"][:2],
                         [{"rom": 0x134, "u": 1}, {"rom": 0x1fc1, "u": 0}])
        self.assertEqual(info["labels"]["0x380"], "uc_1fc0")
        self.assertEqual(info["labels"]["0xc5c"], "uc_1fff")
        self.assertEqual(info["registers"][16], dict(name="rax", offset=128, size=8))
        self.assertEqual(info["regions"][0]["offset"], 4)
        self.assertEqual(info["regions"][-1]["offset"], 4 + 0x380)
        self.assertEqual(sum(r["size"] for r in info["regions"]), 0xc80)
        self.assertEqual(self.plugin.analyze(self.sample, view="info")["architecture"], ZEN2.name)

    def test_disassembly_keeps_unreachable_unknowns_and_full_sequence_words(self):
        listing = self.plugin.analyze(self.sample, view="disasm")["instructions"]
        self.assertEqual(len(listing), 5 * 64)
        self.assertEqual([row["size"] for row in listing[:5]], [8, 8, 8, 8, 4])
        self.assertEqual([row["text"] for row in listing[:6]], [
            "mov.q rcx, rax", "sub.Zq rdx, rax, 0x2a", "jz uc_1fc1",
            "add.q rcx, rcx, 0x1", "sw.complete", "xor.q rcx, rcx, 0x55"])
        self.assertEqual(listing[5]["label"], "uc_1fc1")
        self.assertEqual(listing[6]["text"], "nop")
        self.assertIn("unknown opcode", listing[10]["unsupported"])
        self.assertIn("unknown sequence", listing[-1]["unsupported"])
        with self.assertRaisesRegex(ValueError, "0x381: not a micro-op boundary"):
            self.plugin.analyze(self.sample, view="disasm", entry=0x381)

    def test_immediate_prefix_depends_on_file_position_not_visit_order(self):
        sample = replace(self.sample, 0x398, 0xabcd, 2)
        sample = replace(sample, 0x3a0, 0x121fc1, 4)
        imm = (0xa0 << 47) | (7 << 42) | (1 << 19) | (1 << 17) | 0x9876
        sample = replace(sample, 0x3a4, imm, 8)
        image = self.plugin.load(sample, None)
        first = image.decode(sample[0x3a4:], 0x3a4)
        self.assertIn("0xabcd9876", first.text)
        self.assertEqual(first.operations[0].inputs[0].value, 0xabcd9876)
        self.assertEqual(image.decode(sample[0x3a0:], 0x3a0).text, "sw.branch.imm uc_1fc1")
        self.assertEqual(image.decode(sample[0x3a4:], 0x3a4), first)
        self.assertIn("missing imm32", image.decode(sample[0x3a4:], 0x380).unsupported)
        signed = imm ^ (1 << 16) ^ (1 << 17)
        neg = image.decode(signed.to_bytes(8, "little"), 0x380)
        self.assertEqual(neg.operations[0].inputs[0].value, 0xffffffffffff9876)

    def test_sequence_and_branch_targets_are_logical_not_file_offsets(self):
        image = self.plugin.load(self.sample, None)
        def seq(word):
            return image.decode(word.to_bytes(4, "little"), 0x3a0)
        self.assertEqual(seq(1).operations[0].inputs[0].value, 0x3a4)
        self.assertEqual(seq(2).operations[0].opcode, "RETURN")
        self.assertEqual(seq(0x21fff).operations[0].inputs[0].value, 0xc5c)
        self.assertIn("outside", seq(0x20040).unsupported)
        for number in range(1, 14):
            word = (number << 47) | (1 << 41) | 0x1fc1
            insn = image.decode(word.to_bytes(8, "little"), 0x380)
            self.assertEqual(insn.operations[-1].opcode, "BRANCH" if number == 1 else "COND_BR")
            self.assertEqual(insn.operations[-1].inputs[0].value, 0x3a4)
            if number in (2, 4, 12):
                self.assertTrue(insn.operations[-1].inputs[1].name.startswith("native_"))

    def test_memory_width_scaling_and_refusals(self):
        image = self.plugin.load(self.sample, None)
        def lane(word):
            return image.decode(word.to_bytes(8, "little"), 0x380)
        fields = (1 << 42) | (18 << 31) | (16 << 26) | (17 << 21) | (1 << 19) | (5 << 10) | 3
        load = lane((0xde << 47) | (1 << 45) | fields)
        self.assertEqual(load.text, "ld.w rdx, msr1:[rax + rcx + 0x18]")
        self.assertEqual(load.operations[-1].opcode, "LOAD")
        self.assertEqual(load.operations[-1].output.size, 2)
        store = lane((0xa0 << 47) | (2 << 45) | fields)
        self.assertEqual(store.operations[-1].opcode, "STORE")
        self.assertEqual(store.operations[-1].inputs[1].size, 2)
        for bad in ((0xa0 << 47) | (1 << 45) | fields,
                    0x41 << 47, 0x49 << 47,
                    (0x5f << 47) | (2 << 42), (0xff << 47) | (1 << 39),
                    0x9f << 47, (0x5f << 47) | (1 << 36)):
            self.assertTrue(lane(bad).unsupported, hex(bad))
            self.assertFalse(lane(bad).operations)

    def test_unknown_selection_encryption_and_truncation_are_explicit(self):
        unknown = replace(self.sample, 0x18, 0, 2)
        self.assertEqual(self.plugin.analyze(unknown, architecture=ZEN2.name, view="info")[
            "metadata"]["selection"], "explicit")
        for sample, reason in ((unknown, "select --arch"), (b"z", "truncated"),
                               (self.sample[:0x324], "truncated"), (self.sample[:-1], "truncated"),
                               (replace(self.sample, 0x321, 1, 1), "encrypted"),
                               (replace(self.sample, 0x322, 0x8005, 2), "0x8004"),
                               (zen5()[:-1], "truncated"), (zen5(0x8011), "unsupported")):
            with self.assertRaisesRegex(ValueError, reason):
                self.plugin.analyze(sample, view="info")
        with self.assertRaisesRegex(ValueError, "conflicts"):
            self.plugin.analyze(self.sample, architecture=ZEN1.name, view="info")

    def test_all_package_entries_cpuid_and_zenutils_report(self):
        sample = replace(self.sample, 0x18, 0x8710, 2)
        info = self.plugin.analyze(sample, view="info")
        self.assertEqual(len(info["functions"]), 64)
        self.assertEqual(info["metadata"]["expanded_cpuid"], "0x00870f10")
        self.assertTrue(info["metadata"]["processors"])
        listing = self.plugin.analyze(sample, view="plugin:listing")["text"]
        self.assertIn(".cpuid 0x00008710", listing)
        self.assertEqual(listing.count(".match_reg "), 44)
        self.assertEqual(listing.count("; Slot "), 64)
        self.assertIn("; Slot 63 @ 0x1fff", listing)

    def test_zen5_geometries_are_field_views_never_synthetic_control_flow(self):
        for selector, base, count in ((0x8015, 0x420, 1), (0x8010, 0x348, 375),
                                      (0x8004, 0x380, 64), (0x8005, 0x3c0, 128)):
            info = self.plugin.analyze(zen5(selector), view="info")
            self.assertEqual((info["base"], info["end"]), (base, base + 36 * count))
            meta = info["metadata"]
            self.assertEqual(sum(r["size"] for r in info["regions"]), meta["update_bytes"])
            self.assertEqual(len(meta["matches"]), len(meta["masks"]))
            if selector == 0x8015:
                self.assertEqual(info["regions"][-1]["name"], "padding")
                self.assertEqual((len(meta["matches"]), meta["matches"][0]), (31, 0x1234))
                self.assertEqual((len(meta["masks"]), meta["masks"][0]), (31, 0xcdab))
        rows = self.plugin.analyze(zen5(), view="disasm")["instructions"]
        self.assertIn("AMD_ZEN_REG_SUB", rows[0]["text"])
        self.assertIn("asm=sub", rows[0]["text"])
        self.assertIn("rd=0x12", rows[0]["text"])
        self.assertTrue(rows[-1]["text"].startswith(".seq 0x00000000"))
        for view in ("pseudocode", "cfg", "xrefs", "check", "highc", "llvmc", "lowir", "report"):
            with self.assertRaisesRegex(ValueError, "disassembly-only"):
                self.plugin.analyze(zen5(), view=view)

    def test_experimental_layouts_and_sequence_order_are_opt_in(self):
        sample = zen5_example()
        for layout, base, count in (("exact", 0x418, 370), ("tail", 0x420, 256),
                                    ("manual,split=31:31", 0x420, 2), ("sample-420", 0x420, 256),
                                    ("zentool", 0x418, 370)):
            view = self.plugin.analyze(sample, architecture=f"{ZEN5.name}:layout={layout}", view="info")
            self.assertEqual((view["base"], view["end"]), (base, base + 36 * count))
        scan = self.plugin.analyze(sample, architecture=f"{ZEN5.name}:layout=scan",
                                   view="plugin:scan-boundary")
        self.assertTrue(scan["data"]["boundary_scan"]["candidates"])
        flat = self.plugin.analyze(sample, view="plugin:flow")
        detail = self.plugin.analyze(sample, view="plugin:flow-detail")
        self.assertEqual(flat["data"]["flow_chains"], detail["data"]["flow_chains"])
        self.assertEqual(flat["data"]["flow_chains"][0]["quads"], [0, 1])
        self.assertEqual(flat["data"]["flow_patch_base"], 0x1f00)
        self.assertNotEqual(flat["text"], detail["text"])
        no_base = self.plugin.analyze(sample, view="plugin:flow",
                                      architecture=ZEN5.name + ":base=none,diagnostics=off")
        self.assertIsNone(no_base["data"]["flow_patch_base"])
        self.assertIsNone(no_base["data"]["alignment_diagnostics"])
        for bad in ("layout=other", "split=30:300", "layout=manual", "base=-1", "layout=scan,split=4:4"):
            with self.assertRaises(ValueError):
                self.plugin.analyze(sample, view="info", architecture=f"{ZEN5.name}:{bad}")

    def test_opaque_and_incomplete_inputs_have_no_sequence_interpretation(self):
        for data in (replace(zen5(), 0x321, 1, 1), zen5()[:0x400]):
            options = dict(architecture=ZEN5.name + ":layout=raw")
            report = self.plugin.analyze(data, view="plugin:structure", **options)
            self.assertEqual(report["data"]["confidence"], "raw-only")
            self.assertFalse(report["metadata"]["candidate_quads"])
            for view in ("disasm", "plugin:flow", "plugin:flow-detail"):
                with self.assertRaises(ValueError):
                    self.plugin.analyze(data, view=view, **options)

    def test_prezen_structural_edges_and_roots_without_invented_operations(self):
        sample = prezen_example()
        info = self.plugin.analyze(sample, view="info")
        self.assertTrue(info["graph_only"])
        self.assertEqual([f["entry"] for f in info["functions"]], [0x15000, 0x1501c])
        graph = self.plugin.analyze(sample, view="cfg")
        self.assertEqual(graph["scope"], "structural")
        self.assertEqual(graph["blocks"], 3)
        self.assertEqual(graph["cfg"][0]["successors"], [0x1501c, 0x15008])
        self.assertIn("uc_0c01", self.plugin.analyze(sample, view="plugin:listing")["text"])
        with self.assertRaisesRegex(ValueError, "disassembly-only"):
            self.plugin.analyze(sample, view="pseudocode")

    def test_legacy_triads_keep_stored_bytes_separate_from_logical_addresses(self):
        sample = bytearray(0x40 + 28)
        sample[8:11] = b"\x00\x80\x01"
        sample[0x20:0x22] = b"\x56\x34"
        sample[0x40:] = b"\xff" * 28
        sample[-4:] = bytes.fromhex("ffffefff")
        data = bytes(sample)
        info = self.plugin.analyze(data, view="info")
        self.assertEqual(info["metadata"]["handlers"], {"uc_0c00": 0x3456})
        self.assertEqual(info["regions"][-1]["offset"], 0x40)
        rows = self.plugin.analyze(data, view="disasm")["instructions"]
        self.assertEqual([row["address"] for row in rows], [0x15000, 0x15008, 0x15010, 0x15018])
        self.assertEqual(rows[0]["text"], "add.b eax, 0x0")
        self.assertEqual(rows[-1]["bytes"], "00400000")
        self.assertTrue(info["metadata"]["stored_bytes"].endswith("ffffefff"))
        self.assertEqual(rows[-1]["text"], "sw.complete")
        with self.assertRaisesRegex(ValueError, "disassembly-only"):
            self.plugin.analyze(data)
        with self.assertRaisesRegex(ValueError, "truncated"):
            self.plugin.analyze(data[:-1], view="info")


if __name__ == "__main__":
    unittest.main()
