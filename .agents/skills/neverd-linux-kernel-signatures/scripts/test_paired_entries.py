import json
from pathlib import Path
import struct
import tempfile
import unittest

from paired_entries import audit, checked_sites, verify_replay, check_branches
from build_vmlinux import sha


class PairedEntriesTests(unittest.TestCase):
    def setUp(self):
        self.data = bytes(range(64))
        self.names = {(0, 16): {"first"}, (32, 16): {"second", "alias"}}
        self.rows = [
            {"offset": hex(a), "donor_size": n, "body_sha256": sha(self.data[a:a + n]),
             "sources": {name: "donor" for name in group}}
            for (a, n), group in self.names.items()
        ]
        self.receipt = {"donors": ["donor"], "corroborated_sites": 2}
        self.first = {"addr": "0x0", "name": "first", "func_len": 16,
                      "auto_name": "first", "name_evidence": "image_symbol"}
        self.second = {"addr": "0x20", "name": "second", "aliases": ["alias"],
                       "func_len": 16, "auto_name": "", "name_evidence": "none"}

    def read(self, rows, *, code=None):
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / "sites.jsonl"
            path.write_text("".join(json.dumps(row) + "\n" for row in rows))
            return checked_sites(path, self.receipt, self.data, self.names,
                                 code=self.names if code is None else code)

    def test_reference_replay_reconstructs_and_rechecks_both_instruction_words(self):
        from copy import deepcopy
        from build_vmlinux import Section, Source
        from mapped_references import ReferenceIndex

        old = struct.pack("<II", 0xb0000008, 0x91040108) + self.data[:16]
        new = struct.pack("<II", 0xd0000008, 0x91080108) + self.data[:16]
        data = new.ljust(0x2200, b"\0") + self.data
        source = Source("t", "arm/64", {}, {}, (0, 0), {},
                        objects=({2: Section(".data", 0x102200, self.data)},
                                 [(2, 0, 16, "item"), (2, 16, 16, "next")]))
        paired = ReferenceIndex.from_source(source), 0x100000
        ref = {"page": 0, "low": 4, "donor_va": "0x2100", "image_offset": "0x2200",
               "object": "item", "field": 0, "size": 16, "sha256": sha(self.data[:16])}
        proof = {"edges": [], "changed_words": 2, "donor_body_sha256": sha(old),
                 "changes": [[0, 0xb0000008], [4, 0x91040108]], "donor_va": "0x1000",
                 "references": [ref]}
        receipt = {"branch_check": {"sites": 1}, "reference_check": {"sites": 1},
                   "reference_map_sha256": "a" * 64}

        def check(p, evidence=paired):
            site = {0: {"donor_size": 24, "branch_proof": p}}
            check_branches(site, receipt, data, {(0, 24): {"x"}}, references=evidence)

        check(proof)
        with self.assertRaisesRegex(ValueError, "reference"):
            check(proof, None)
        for change in ({"object": "other"}, {"size": 8}, {"field": 4}, {"sha256": "wrong"},
                       {"image_offset": "0x2208"}, {"donor_va": "0x2108"}, {"low": 0},
                       {"links": None}, {"links": []}):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "reference"):
                check(proof | {"references": [ref | change]})
        for bad in ({"changes": []}, {"references": []}, {"donor_body_sha256": "bad"},
                    {"changed_words": 1}, {"changes": [[1, 0], [4, 1]]}):
            with self.assertRaisesRegex(ValueError, "reference"):
                check(proof | bad)
        changed = deepcopy(proof)
        changed["changes"][1][1] ^= 1
        with self.assertRaisesRegex(ValueError, "reference"):
            check(changed)

    def test_marked_slot_replay_requires_a_unique_paired_target(self):
        from build_vmlinux import Section, Source
        from mapped_references import ReferenceIndex

        base, slot = 0x100000, 0x2200
        old = struct.pack("<II", 0xb0000008, 0x91040108) + self.data[:16]
        new = struct.pack("<II", 0xd0000008, 0x91080108) + self.data[:16]
        stub = struct.pack("<II", 0xd503245f, 0x14000000 | (-(slot + 4) // 4 & 0x3ffffff))
        data = new.ljust(slot, b"\0") + stub
        code = Section(".text", base, data, ((0, len(data)),))
        source = Source("t", "arm/64", {1: code},
                        {(1, 0, 24): {"x"}, (1, slot, 8): {"x.cfi_jt"},
                         (1, slot + 8, 0): {"end"}},
                        (base + slot, base + slot + 8), {}, objects=({}, []))
        ref = {"page": 0, "low": 4, "donor_va": "0x2100", "image_offset": hex(slot),
               "slot": "x.cfi_jt", "callee": "x", "donor_marker": "__typeid__ZTSFvvE_global_addr"}
        proof = {"edges": [], "changed_words": 2, "donor_body_sha256": sha(old),
                 "donor_va": "0x1000", "changes": [[0, 0xb0000008], [4, 0x91040108]]}
        receipt = {"branch_check": {"sites": 1}, "reference_check": {"sites": 1},
                   "reference_map_sha256": "a" * 64, "verify_cfi_markers": True,
                   "linkage_check": {"sites": 1, "export_loads": 0, "marked_slots": 1}}

        def check(record):
            site = {0: {"donor_size": 24, "branch_proof": proof | {"references": [record]}}}
            check_branches(site, receipt, data, {(0, 24): {"x"}},
                           references=(ReferenceIndex.from_source(source), base))

        check(ref)
        for change in ({"donor_marker": "x"}, {"slot": "y.cfi_jt"}, {"callee": "y"}):
            with self.assertRaisesRegex(ValueError, "reference"):
                check(ref | change)
        source.functions[1, slot, 1] = {ref["donor_marker"]}
        with self.assertRaisesRegex(ValueError, "reference"):
            check(ref)

    def test_linkage_cannot_be_silently_enabled_or_removed(self):
        counts = {"sites": 0, "export_loads": 0, "marked_slots": 0}
        receipt = {"reference_check": {"sites": 0}, "reference_map_sha256": "a" * 64,
                   "verify_cfi_markers": True, "linkage_check": counts}
        check_branches({}, receipt, self.data, {})
        for change in ({"verify_cfi_markers": False}, {"linkage_check": None},
                       {"linkage_check": counts | {"marked_slots": 1}}):
            with self.assertRaisesRegex(ValueError, "linkage"):
                check_branches({}, receipt | change, self.data, {})

    def test_bind_export_versions_and_paired_table_bytes(self):
        from build_vmlinux import Section
        from paired_entries import paired_versions, verify_export_sections

        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "Module.symvers"
            path.write_text("0x12345678\titem\tvmlinux\tEXPORT_SYMBOL\t\n")
            receipt = {"export_versions_sha256": sha(path.read_bytes())}
            self.assertEqual(paired_versions(receipt, path)["item"][0], 0x12345678)
            with self.assertRaisesRegex(ValueError, "versions"):
                paired_versions(receipt, None)
            with self.assertRaisesRegex(ValueError, "versions"):
                paired_versions({}, path)
            path.write_text(path.read_text().replace("78", "79"))
            with self.assertRaisesRegex(ValueError, "versions"):
                paired_versions(receipt, path)
        for table in ("__kcrctab", "__ksymtab_gpl", "__ksymtab_strings"):
            section = Section(table, 0x1010, self.data[16:24])
            verify_export_sections([section], self.data, 0x1000)
            with self.assertRaisesRegex(ValueError, "export table"):
                verify_export_sections([section], self.data, 0x1001)

    def test_receipt_binds_image_and_pat_before_any_sdk_use(self):
        with tempfile.TemporaryDirectory() as root:
            profile = Path(root)
            image = profile / "Image"
            data = bytes(56) + b"ARM\x64" + bytes(4)
            name = f"kernel-{sha(data)}.pat"
            image.write_bytes(data)
            (profile / name).write_bytes(b"changed")
            (profile / "receipt.json").write_text(json.dumps({
                "target_only": True, "file": name, "image_sha256": sha(data),
                "pattern_sha256": sha(b"original")}))
            with self.assertRaisesRegex(ValueError, "PAT digest"):
                audit(image, None, profile, None)
            image.write_bytes(data + bytes(4))
            with self.assertRaisesRegex(ValueError, "not the raw"):
                audit(image, None, profile, None)

    def test_accepts_only_supported_extents_and_reports_the_difference(self):
        sites = self.read(self.rows)
        self.assertEqual(verify_replay([self.first], [self.second, self.first], sites), [32])
        both = [self.first, self.second]
        self.assertEqual(verify_replay(both, both, sites), [])

    def test_wrong_extent_body_donor_or_alias_is_not_an_entry_hint(self):
        for change in ({"offset": "0x24"}, {"donor_size": 12}, {"body_sha256": "other"},
                       {"sources": {"wrong": "donor"}}, {"sources": {"second": "other"}},
                       {"sources": {}}, {"offset": "0x0"}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.read([self.rows[0], self.rows[1] | change])
        with self.assertRaises(ValueError):
            self.read(self.rows[:1])

    def test_complete_external_edge_list_is_checked_against_the_target(self):
        # BL to 0x20, followed by an internal B and three non-branches.
        self.data = bytes.fromhex("08000094 ffffff17") + self.data[8:]
        self.names = {(0, 20): {"first"}, (32, 16): {"second"}}
        edge = {"offset": 0, "image_offset": "0x20", "callee": "second"}
        proof = {"changed_words": 1, "edges": [edge]}
        self.rows[0].update(donor_size=20, body_sha256=sha(self.data[:20]), branch_proof=proof)
        self.rows[1]["sources"] = {"second": "donor"}
        self.receipt["branch_check"] = {"sites": 1}
        self.assertEqual(set(self.read(self.rows)), {0, 32})
        for edges in ([], [edge, edge], [edge | {"callee": "first"}],
                      [edge | {"image_offset": "0x24"}], [edge | {"offset": 4}]):
            with self.subTest(edges=edges), self.assertRaisesRegex(ValueError, "branch"):
                self.read([self.rows[0] | {"branch_proof": proof | {"edges": edges}},
                           self.rows[1]])
        for key in self.names:
            with self.subTest(absent=key), self.assertRaisesRegex(ValueError, "branch"):
                self.read(self.rows, code={key: self.names[key]})
        self.rows[0].pop("branch_proof")
        with self.assertRaisesRegex(ValueError, "branch"):
            self.read(self.rows)

    def test_recheck_complete_alias_set_and_literal_digest(self):
        data = bytes.fromhex("08000094") + self.data[4:]
        edge = {"offset": 0, "image_offset": "0x20", "callee": "alias",
                "callee_aliases": ["second"], "callee_size": 16,
                "callee_sha256": sha(data[32:48])}
        proof = {"changed_words": 1, "edges": [edge]}
        site = {0: {"donor_size": 16, "branch_proof": proof}}
        receipt = {"branch_check": {"sites": 1}, "verify_callee_aliases": True}
        check_branches(site, receipt, data, self.names)
        for change in ({"callee_size": 20}, {"callee_aliases": []},
                       {"callee_aliases": ["alias"]}, {"callee_sha256": "bad"}):
            proof["edges"] = [edge | change]
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "alias"):
                check_branches(site, receipt, data, self.names)
        proof["edges"] = [edge]
        with self.assertRaisesRegex(ValueError, "alias"):
            check_branches(site, receipt, data, self.names | {(32, 24): {"other"}})

    def test_check_replacement_tail_and_paired_table_location(self):
        from paired_entries import paired_table
        data = bytes.fromhex("08000094") + self.data[4:] + struct.pack("<iiHBB", -60, -52, 5, 4, 4)
        receipt = {"branch_check": {"sites": 1}, "alternatives": [64, 76]}
        table = paired_table(receipt, data, (0x1040, data[64:]), 0x1000)
        edge = {"offset": 0, "image_offset": "0x20", "callee": "second"}
        tail = {"end": "0x14", "records": [[4, 16, 5, 4]], "sha256": sha(data[16:20])}
        proof = {"changed_words": 1, "edges": [edge], "alternatives": tail}
        site = {0: {"donor_size": 16, "branch_proof": proof}}
        check_branches(site, receipt, data, self.names, table=table)
        for invalid in (None, (0x1044, data[64:]), (0x1040, bytes(12))):
            with self.subTest(section=invalid), self.assertRaisesRegex(ValueError, "alternative"):
                paired_table(receipt, data, invalid, 0x1000)
        for change in ({"end": "0x18"}, {"sha256": "bad"}, {"records": [[4, 16, 4, 4]]}):
            proof["alternatives"] = tail | change
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "alternative"):
                check_branches(site, receipt, data, self.names, table=table)

    def test_tail_cannot_be_omitted_or_extend_past_a_text_label(self):
        from paired_entries import check_branch_ends
        proof = {"alternatives": {"end": "0x14"}}
        sites = {0: {"donor_size": 16, "branch_proof": proof}}
        symbols = ["1000 10 T first", "1010 0 D data", "1014 10 t next", "1014 10 W alias"]
        check_branch_ends(sites, symbols, 0x1000, 64)
        with self.assertRaisesRegex(ValueError, "branch end"):
            check_branch_ends(sites, symbols + ["1010 0 T marker"], 0x1000, 64)
        proof.clear()
        with self.assertRaisesRegex(ValueError, "branch end"):
            check_branch_ends(sites, symbols, 0x1000, 64)
        check_branch_ends(sites, symbols + ["1010 0 T marker"], 0x1000, 64)

    def test_no_partial_results_or_new_or_changed_automatic_names(self):
        sites = self.read(self.rows)
        for replay in ([self.first], [self.second],
                       [self.first | {"auto_name": ""}, self.second],
                       [self.first, self.second | {"aliases": []}],
                       [self.first, self.second | {"auto_name": "alias",
                                                   "name_evidence": "image_symbol"}]):
            with self.subTest(replay=replay), self.assertRaises(ValueError):
                verify_replay([self.first], replay, sites)


if __name__ == "__main__":
    unittest.main()
