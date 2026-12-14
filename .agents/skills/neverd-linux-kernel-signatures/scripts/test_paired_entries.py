import json
from pathlib import Path
import tempfile
import unittest

from paired_entries import audit, checked_sites, verify_replay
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
