"""Offline source pinning, explicit partitioning and oracle invariants."""
from hashlib import sha256
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

from scripts.fixtures import make_open_function_samples as generator


class CaseTests(unittest.TestCase):
    def test_all_cases_are_pinned_and_have_two_nonconstant_disjoint_suites(self):
        table = generator.cases()
        catalog = json.loads(generator.CATALOG.read_text())
        seen = set()
        for project, record in catalog.items():
            with self.subTest(project=project):
                self.assertRegex(record["revision"], "^[a-f0-9]{40}$")
                self.assertTrue(record["notices"])
                self.assertTrue(set(record["notices"]).issubset(record["files"]))
                for key, value in record["files"].items():
                    self.assertFalse(Path(key).is_absolute())
                    self.assertNotIn("..", Path(key).parts)
                    self.assertRegex(value, "^[a-f0-9]{64}$")
            for path, group in record["slices"].items():
                self.assertIn(path, record["files"])
                for symbol, (first, last) in group.items():
                    self.assertNotIn(symbol, seen)
                    seen.add(symbol)
                    self.assertTrue(0 < first <= last)
                    with self.subTest(symbol=symbol):
                        suites = generator.vectors(symbol, table[symbol])
                        self.assertEqual(suites, generator.vectors(symbol, table[symbol]))
                        self.assertEqual(set(suites), {"primary", "replay"})
                        inputs = set()
                        for items in suites.values():
                            self.assertGreaterEqual(len(items), 32)
                            self.assertGreater(len({row["expected"] for row in items}), 1)
                            for row in items:
                                key = tuple(row["args"])
                                self.assertNotIn(key, inputs)
                                inputs.add(key)
        self.assertEqual(set(table), seen)

    def test_reviewed_split_covers_each_project_and_keeps_families_together(self):
        catalog = json.loads(generator.CATALOG.read_text())
        plan = json.loads(generator.CATALOG.with_name("open_integer_partition.json").read_text())
        cases = generator.cases()
        splits, excluded = generator.partition(plan, catalog, set(cases), allow_training=True)
        self.assertEqual(set(splits.values()), {"train", "valid", "test"})
        seen = {}
        for project, record in catalog.items():
            symbols = {name for group in record["slices"].values() for name in group}
            included = symbols.difference(excluded)
            self.assertTrue(included, project)
            for symbol in included:
                family = cases[symbol][0]
                self.assertEqual(seen.setdefault(family, splits[project]), splits[project], family)

    def test_only_linkage_changes_and_declaration_can_be_anonymized(self):
        raw = b"// test\nstatic inline int sample(int x) { /* static */ return x-3; }\n"
        definition, digest = generator.extracted(raw, 2, 2, "sample")
        self.assertEqual(definition.split(b"{", 1)[1], raw.split(b"{", 1)[1])
        self.assertEqual(digest, sha256(raw.splitlines(keepends=True)[1]).hexdigest())
        with self.assertRaises(ValueError):
            generator.extracted(raw, 2, 2, "other")
        with self.assertRaises(ValueError):
            generator.extracted(b'int sample(int x) {\n#include "extra.h"\n}', 1, 3, "sample")


class PartitionTests(unittest.TestCase):
    def setUp(self):
        scratch = TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name)
        self.cache = self.root / "cache"
        self.project = "test/math"
        repo = self.cache / self.project
        repo.mkdir(parents=True)
        self.header = repo / "math.h"
        self.header.write_text("static int a1(int x) {return x;}\nstatic int a2(int x) {return -x;}\n")
        notice = repo / "LICENSE"
        notice.write_text("test notice\n")
        self.ledger = self.root / "catalog.json"
        files = {f.name: generator.digest(f.read_bytes()) for f in (self.header, notice)}
        self.ledger.write_text(json.dumps({
            self.project: dict(license="MIT", revision="0"*40, files=files, notices=["LICENSE"],
                               slices={"math.h": {"a1": [1, 1], "a2": [2, 2]}})}))
        cases = {"a1": ("identity", ((0, 255),), lambda x: x),
                 "a2": ("negative", ((0, 255),), lambda x: -x)}
        for p in (patch.object(generator, "CATALOG", self.ledger), patch.object(generator, "cases", return_value=cases)):
            p.start()
            self.addCleanup(p.stop)
        self.plan = dict(catalog=generator.digest(self.ledger.read_bytes()),
                         projects={self.project: "train"}, quarantine={"a2": "cross-split shape"})

    def test_offline_default_does_not_license_or_export_training(self):
        output = self.root / "source"
        generator.generate(self.cache, output)
        unit, = json.loads((output / "spec.json").read_text())["units"]
        self.assertEqual((unit["split"], unit["usage"]), ("regression", "evaluation"))
        self.assertEqual(set(unit["origin"]), {"a1", "a2"})
        self.assertEqual((output / "upstream" / self.project / "LICENSE").read_text(), "test notice\n")
        with self.assertRaises(FileExistsError):
            generator.generate(self.cache, output)

    def test_corrupt_source_or_notice_is_never_consumed(self):
        for file in (self.header, self.header.parent / "LICENSE"):
            data = file.read_bytes()
            file.write_bytes(data + b"new version\n")
            with self.assertRaisesRegex(ValueError, "unreviewed"):
                generator.generate(self.cache, self.root / ("bad-" + file.name))
            file.write_bytes(data)

    def test_partition_binds_the_ledger_and_requires_explicit_permission(self):
        invalid = [dict(self.plan, projects={}), dict(self.plan, catalog="0"*64),
                   dict(self.plan, projects={self.project: "unknown"}),
                   dict(self.plan, quarantine={"typo": "wrong"})]
        for i, plan in enumerate(invalid):
            with self.assertRaises(ValueError):
                generator.generate(self.cache, self.root / str(i), plan, allow_training=True)
        with self.assertRaisesRegex(ValueError, "allow-training"):
            generator.generate(self.cache, self.root / "forbidden", self.plan)
        output = self.root / "source"
        result = generator.generate(self.cache, output, self.plan, allow_training=True)
        self.assertEqual(result["functions"], 1)
        spec = json.loads((output / "spec.json").read_text())
        self.assertEqual(spec["partition"], self.plan)
        unit, = spec["units"]
        self.assertEqual((unit["split"], unit["usage"]), ("train", "training"))
        self.assertEqual(unit["families"], {"a1": "identity"})
        self.assertNotIn("a2", (output / unit["source"]["path"]).read_text())
        self.assertEqual(set(json.loads((output / unit["vectors"]["path"]).read_text())), {"a1"})
