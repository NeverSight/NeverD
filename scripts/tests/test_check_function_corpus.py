"""Denominators, route-specific admission and frozen stage bindings."""
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from scripts import check_function_corpus as check
from scripts import function_corpus as fc


class CheckTests(unittest.TestCase):
    def test_incomplete_views_stay_in_the_frozen_population(self):
        examples = []
        for group, result in (("a", "match"), ("a", "match"), ("b", "unsupported")):
            examples.append({"group_id": group, "split": "test", "arch": "aarch64",
                             "level": "O1", "eligible": [],
                             "results": {"highc": {"status": result, "checked": 0, "total": 2}}})
        report = check.summary(examples)
        self.assertEqual(report["routes"]["highc"]["instances"], 3)
        self.assertEqual(report["routes"]["highc"]["group_pass_rate"], 0.5)
        self.assertEqual(report["routes"]["highc"]["total"], 6)

    def test_failed_reference_never_publishes(self):
        views = {"asm": "code", "asm_ir": None}
        result = {"reference": {"status": "match"}, "highc": {"status": "mismatch"}}
        self.assertEqual(check.eligible(views, result, None), ["asm"])
        self.assertEqual(check.eligible(views, result, "duplicate"), [])
        result["reference"]["status"] = "mismatch"
        self.assertEqual(check.eligible(views, result, None), [])

    def test_incompatible_stages_and_repeated_ids_are_not_paired(self):
        with TemporaryDirectory() as d:
            root = Path(d)
            fc.write_rows(root / "views.jsonl", [{"instance_id": "a"}, {"instance_id": "a"}])
            fc.seal(root, "views", inputs_sha256="other")
            with self.assertRaisesRegex(ValueError, "inputs"):
                check.load_views(root, "this", {"a"})
            with self.assertRaisesRegex(ValueError, "duplicate"):
                check.load_views(root, "other", {"a"})
            with self.assertRaisesRegex(ValueError, "foreign"):
                check.load_views(root, "other", {"b"})


    def test_reject_unpaired_and_nested_outputs_before_compilation(self):
        with TemporaryDirectory() as d:
            root = Path(d)
            with self.assertRaisesRegex(ValueError, "both sealed"):
                check.check(root, root, root / "checks", {})
            with self.assertRaisesRegex(ValueError, "together"):
                check.check(root / "corpus", root / "views", root / "out", {},
                            candidates=root / "submitted.jsonl")

    def test_published_pairs_are_deduplicated_and_held_out_answers_stay_private(self):
        from unittest.mock import patch
        with TemporaryDirectory() as d:
            root = Path(d)
            corpus, views, out = (root / name for name in ("corpus", "views", "checks"))
            inputs, truth = corpus / "inputs", corpus / "truth"
            for path in (inputs, views, truth):
                path.mkdir(parents=True)
            rows, rendered = [], []
            for i, split in enumerate(("train", "train", "valid", "test", "regression")):
                key = str(i)
                rows.append(dict(instance_id=key, group_id=split, split=split,
                                 duplicate_of="0" if i == 1 else None, arch="x86_64", level="Os",
                                 build_id=key, entry=1, abi="sysv"))
                fc.save(truth / (key + ".json"), dict(reference="reference" + key, vectors={}))
                rendered.append(dict(instance_id=key, asm="mov" + key, asm_ir="ir" + key,
                                     highc="incorrect C", llvmc=None))
            fc.write_rows(corpus / "instances.jsonl", rows)
            fc.seal(inputs, "inputs")
            binding = fc.digest(inputs / "manifest.json")
            fc.seal(corpus, "corpus", inputs_sha256=binding)
            fc.write_rows(views / "views.jsonl", rendered)
            fc.seal(views, "views", inputs_sha256=binding)

            def verdict(_elf, _arch, _pc, text, *args, **kwargs):
                return {"status": "match" if text.startswith("reference") else "mismatch"}

            with patch.object(check.verifier, "verify", side_effect=verdict):
                report = check.check(corpus, views, out, {})
            self.assertEqual(report["routes"]["llvmc"]["status"], {"skipped": 5})
            self.assertEqual(report["routes"]["highc"]["status"], {"mismatch": 5})
            fc.verify_stage(out, "checks")
            files = sorted((out / "approved").glob("*"))
            self.assertEqual([x.name for x in files], [
                "train-asm.jsonl", "train-asm_ir.jsonl", "valid-asm.jsonl", "valid-asm_ir.jsonl"])
            for path in files:
                key = "0" if path.name.startswith("train") else "2"
                pair, = fc.read_rows(path)
                self.assertEqual(pair["instance_id"], key)
                self.assertEqual(pair["target"], "reference" + key)
                self.assertNotIn("incorrect C", path.read_text())
