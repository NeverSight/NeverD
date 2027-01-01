"""Check fixture provenance, partitioning and independent vector contracts."""
from collections import Counter
import hashlib
import json
from pathlib import Path
import tempfile
import unittest

from scripts.fixtures import make_function_samples as samples


class SampleTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name) / "samples"

    def test_small_reproducible_spec_and_mask_witness(self):
        samples.generate(self.root)
        second = self.root.with_name("second")
        samples.generate(second)
        spec = self.root / "spec.json"
        self.assertEqual(spec.read_bytes(), (second / "spec.json").read_bytes())
        with self.assertRaises(FileExistsError):
            samples.generate(self.root)
        units = json.loads(spec.read_text())["units"]
        self.assertEqual(sum(len(json.loads((self.root / u["vectors"]["path"]).read_text()))
                             for u in units), 11)
        bands = next(u for u in units if u["id"] == "bands")
        self.assertEqual(bands["usage"], "evaluation")
        vectors = json.loads((self.root / bands["vectors"]["path"]).read_text())
        self.assertIn({"args": [65536, 16, 0], "expected": 1}, vectors["window"]["replay"])

    def test_extended_preserves_families_and_separates_vector_suites(self):
        samples.generate(self.root, extended=True)
        spec = json.loads((self.root / "spec.json").read_text())
        self.assertEqual(spec["schema"], "neverd.function.sources.v1")
        expanded = [u for u in spec["units"] if u["split"] != "regression"]
        self.assertEqual(len({u["family"] for u in expanded}), 20)
        self.assertEqual(Counter(u["split"] for u in expanded), {"train": 14, "valid": 3, "test": 3})
        for unit in spec["units"]:
            self.assertEqual(unit["usage"], "training" if unit["split"] == "train" else "evaluation")
            for key in ("source", "vectors"):
                data = (self.root / unit[key]["path"]).read_bytes()
                self.assertEqual(hashlib.sha256(data).hexdigest(), unit[key]["sha256"])
            vectors = json.loads((self.root / unit["vectors"]["path"]).read_text())
            if unit["split"] != "regression":
                self.assertEqual(len(vectors), 5)
            for suites in vectors.values():
                self.assertEqual({k: len(v) for k, v in suites.items()}, {"primary": 32, "replay": 32})
                rows = suites["primary"] + suites["replay"]
                self.assertEqual(len({tuple(v["args"]) for v in rows}), 64)
                self.assertTrue(all(0 <= v["expected"] < 2**64 for v in rows))
