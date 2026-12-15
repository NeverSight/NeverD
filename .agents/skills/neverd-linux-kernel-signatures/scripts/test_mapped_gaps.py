import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from mapped_gaps import audit, catalog_offsets, explain
from build_vmlinux import ImageCheck, Section, Source, sha


A, B = bytes(range(32)), bytes(range(32, 64))


def donor(body, *names):
    return Source("test", "arm/64", {1: Section(".text", 4096, body)},
                  {(1, 0, len(body)): set(names)}, (0, 0), {"vmlinux_sha256": sha(body)})


class GapTests(unittest.TestCase):
    def test_reference_settings_are_bound_to_the_map_and_catalog(self):
        import struct

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            image, offsets, refs = root / "Image", root / "text", root / "data"
            body = struct.pack("<II", 0xd0000008, 0x91080108) + A[:16]
            head = bytes(56) + b"ARM\x64" + bytes(4)
            image.write_bytes((head + body + b"Linux version 5\0").ljust(0x2200, b"\0") + B)
            offsets.write_text("0 T _text\n40 t caller\n58 t end\n")
            refs.write_text("100000 T _text\n100058 R linux_banner\n102200 D item\n102210 d next\n")
            source = donor(struct.pack("<II", 0xb0000008, 0x91040108) + A[:16], "caller")
            source.sections[1].code_ranges = ((0, 24),)
            source.objects = ({2: Section(".data", 0x2100, B)},
                              [(2, 0, 16, "item"), (2, 16, 16, "next")])
            reply = [{"addr": "0x40", "name": "caller", "func_len": 24, "auto_name": ""}]
            with patch("mapped_gaps.load", return_value=source), \
                    patch("mapped_gaps.subprocess.check_output", return_value=json.dumps(reply)):
                args = image, offsets, ["donor"], "neverd"
                with self.assertRaisesRegex(ValueError, "requires --verify-branches"):
                    audit(*args, None, reference_map=refs)
                rows, summary = audit(*args, None, verify_branches=True, reference_map=refs)
                self.assertEqual(summary["reference_map_sha256"], sha(refs.read_bytes()))
                self.assertEqual(summary["reference_check"]["matched_addresses"], 1)
                self.assertEqual((rows[1]["reference_pairs"], rows[1]["branch_words"]), (1, 2))
                self.assertNotIn("linkage_check", summary)
                versions = root / "Module.symvers"
                versions.write_text("0xa1234567\titem\tvmlinux\tEXPORT_SYMBOL\t\n")
                for flag in ({"verify_cfi_markers": True}, {"export_versions": versions}):
                    with self.assertRaisesRegex(ValueError, "requires --reference-map"):
                        audit(*args, None, verify_branches=True, **flag)
                same, extended = audit(*args, None, verify_branches=True, reference_map=refs,
                                       export_versions=versions, verify_cfi_markers=True)
                self.assertEqual(rows, same)
                self.assertEqual(extended["export_versions_sha256"], sha(versions.read_bytes()))
                self.assertIs(extended["verify_cfi_markers"], True)
                self.assertEqual(extended["linkage_check"],
                                 {"sites": 0, "export_loads": 0, "marked_slots": 0})
                catalog = root / "catalog"
                catalog.write_text("0\n")
                rows, summary = audit(*args, catalog, verify_branches=True, reference_map=refs)
                self.assertNotIn("reference_pairs", rows[0])
                self.assertEqual(summary["reference_check"]["sites"], 0)

    def test_exclusions_mismatch_and_absence_are_different(self):
        image = ImageCheck(A + B + A, {0: {"x"}, 32: {"f"}, 64: {"g"}}, {})
        _, sites, reasons = explain(image, [donor(A, "f"), donor(A[:8], "g")])
        self.assertFalse(sites)
        self.assertEqual(reasons, {0: "no_name", 32: "bytes_differ", 64: "ineligible:short"})

    def test_other_labels_competing_sizes_and_target_alignment(self):
        image = ImageCheck(A + B + b"x" + A, {0: {"f"}, 1: {"inside"}, 65: {"f"}}, {})
        self.assertEqual(explain(image, [donor(A, "f")])[2][0], "interior_label")
        for sources in [[donor(A, "f"), donor(A + B, "f")],
                        [donor(A + B, "f"), donor(A, "f")]]:
            _, _, reasons = explain(image, sources)
            self.assertEqual(reasons[0], "competing_lengths")
            self.assertEqual(reasons[65], "unaligned_entry")

    def test_full_map_not_the_catalog_decides_shared_names_and_copies(self):
        image = ImageCheck(A + A, {0: {"f"}, 32: {"g"}}, {})
        _, sites, reasons = explain(image, [donor(A, "f", "g")])
        self.assertFalse(sites)
        self.assertEqual(reasons, {0: "disjoint_names", 32: "disjoint_names"})
        _, _, reasons = explain(image, [donor(A, "f")])
        self.assertEqual(reasons[0], "unverified_copy")
        image.names[32].add("f")
        _, sites, _ = explain(image, [donor(A, "f", "g")])
        self.assertEqual(set(sites), {0, 32})

    def test_exact_name_alias_and_full_body_are_required(self):
        image = ImageCheck(A, {0: {"alias"}}, {})
        _, sites, _ = explain(image, [donor(A, "f", "alias")])
        self.assertEqual(set(sites[0]["sources"]), {"alias"})
        _, _, reasons = explain(image, [donor(A[:-1] + b"x", "alias")])
        self.assertEqual(reasons, {0: "bytes_differ"})
        self.assertEqual(explain(image, [donor(A, "alias$abc")])[2], {0: "no_name"})

    def test_verified_branch_counts_follow_the_catalog_and_require_opt_in(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            image, offsets, catalog = root / "Image", root / "map", root / "catalog"
            image.write_bytes(bytes(56) + b"ARM\x64" + bytes(4) +
                              bytes.fromhex("08000094") + A[:16] + bytes(12) + B)
            offsets.write_text("0 T _text\n40 T caller\n54 t next\n60 t callee\n")
            source = donor(bytes.fromhex("05000094") + A[:16] + B, "caller")
            source.functions = {(1, 0, 20): {"caller"}, (1, 20, 32): {"callee"}}
            source.sections[1].code_ranges = ((0, 52),)
            results = [{"addr": "0x60", "name": "callee", "func_len": 32, "auto_name": ""}]
            with patch("mapped_gaps.load", return_value=source) as load, \
                    patch("mapped_gaps.subprocess.check_output") as cli:
                args = image, offsets, ["donor"], "neverd"
                cli.return_value = json.dumps(results)
                rows, summary = audit(*args, None)
                self.assertNotIn("branch_check", summary)
                self.assertEqual(rows[1]["status"], "bytes_differ")
                catalog.write_text("40\n")
                rows, summary = audit(*args, catalog, verify_branches=True)
                load.assert_called_with("donor", "donor", None, arm64_code=True)
                self.assertEqual(rows[0]["status"], "not_returned")
                self.assertEqual(rows[0]["branch_words"], 1)
                self.assertEqual(summary["branch_check"],
                                 {"sites": 1, "matched_addresses": 0, "automatic": 0})
                results.append({"addr": "0x40", "name": "caller", "func_len": 20,
                                "auto_name": "caller", "name_evidence": "image_symbol"})
                cli.return_value = json.dumps(results)
                _, summary = audit(*args, catalog, verify_branches=True)
                self.assertEqual(summary["branch_check"],
                                 {"sites": 1, "matched_addresses": 1, "automatic": 1})
                catalog.write_text("60\n")
                rows, summary = audit(*args, catalog, verify_branches=True)
                self.assertNotIn("branch_words", rows[0])
                self.assertEqual(summary["branch_check"]["sites"], 0)

    def test_groups_require_whole_callee_and_extra_switch(self):
        image = ImageCheck(bytes.fromhex("08000094") + A[:16] + bytes(12) + B,
                           {0: {"caller"}, 20: {"next"}, 32: {"callee", "second"}}, {})
        source = donor(bytes.fromhex("05000094") + A[:16] + B, "caller")
        source.functions = {(1, 0, 20): {"caller"}, (1, 20, 32): {"callee", "second"}}
        source.sections[1].code_ranges = ((0, 52),)
        self.assertEqual(explain(image, [source], verify_branches=True)[2][0], "bytes_differ")
        _, sites, _ = explain(image, [source], verify_branches=True, verify_callee_aliases=True)
        self.assertEqual(sites[0]["branch_proof"]["edges"][0]["callee_aliases"], ["second"])
        image.data = image.data[:-1] + b"!"
        _, _, missing = explain(image, [source], verify_branches=True, verify_callee_aliases=True)
        self.assertEqual(missing[0], "bytes_differ")

    def test_catalog_and_actual_replay(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            image, offsets, catalog = root / "Image", root / "map", root / "offsets"
            image.write_bytes(bytes(56) + b"ARM\x64" + bytes(4) + A + A)
            offsets.write_text("0 T _text\n40 T f\n60 t f\n")
            for text in ("", "0x40\n40\n", "44\n", "-1\n"):
                catalog.write_text(text)
                with self.assertRaises(ValueError):
                    catalog_offsets(catalog, {0, 64, 96})
            catalog.write_text("0x40\n60\n")
            good = [{"addr": "0x40", "name": "f", "func_len": 32, "auto_name": ""}]
            with patch("mapped_gaps.load", return_value=donor(A, "f")), \
                    patch("mapped_gaps.subprocess.check_output", return_value=json.dumps(good)):
                rows, summary = audit(image, offsets, ["donor"], "neverd", catalog)
                self.assertEqual(summary["counts"], {"matched": 1, "not_returned": 1})
                self.assertEqual(summary["catalog"], 2)
                self.assertEqual(summary["addresses"], 3)
                with self.assertRaisesRegex(ValueError, "duplicate donor"):
                    audit(image, offsets, ["one", "two"], "neverd", catalog)
                self.assertEqual([(r["offset"], r["status"]) for r in rows],
                                 [("0x40", "matched"), ("0x60", "not_returned")])
                good[0]["name"] = "wrong"
                with patch("mapped_gaps.subprocess.check_output", return_value=json.dumps(good)):
                    with self.assertRaisesRegex(ValueError, "unverified replay"):
                        audit(image, offsets, ["donor"], "neverd", catalog)


if __name__ == "__main__":
    unittest.main()
