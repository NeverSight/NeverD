"""Checks for the offline, same-build function corpus."""
import importlib.util
import os
from pathlib import Path
import json
import shutil
import tempfile
import unittest

from scripts import function_corpus as fc
from scripts import prepare_function_corpus as prepare


def sample(split="train", unit="first"):
    return dict(instance_id=unit, family_id=unit, source_id=unit, split=split,
                project=unit, binary_sha256=unit, body_sha256=unit,
                arch="x86_64", normalized_sha256=unit, shape_sha256=unit)


class SplitTests(unittest.TestCase):
    def test_indirect_cross_split_duplicate_is_rejected(self):
        rows = [sample(), sample("train", "twin"), sample("test", "blind")]
        rows[1]["normalized_sha256"] = rows[0]["normalized_sha256"]
        rows[2]["body_sha256"] = rows[1]["body_sha256"]
        with self.assertRaisesRegex(ValueError, "cross-split"):
            prepare.group_instances(rows)

    def test_shape_and_project_and_binary_are_independent_guards(self):
        for key in ("shape_sha256", "project", "family_id", "source_id",
                    "normalized_sha256", "binary_sha256", "body_sha256"):
            with self.subTest(key=key):
                first, second = sample(), sample("valid", "second")
                second[key] = first[key]
                with self.assertRaisesRegex(ValueError, "cross-split"):
                    prepare.group_instances([first, second])

    def test_one_group_does_not_mean_one_function(self):
        a, b, c = sample(), sample(unit="b"), sample(unit="c")
        a["family_id"] = b["family_id"]
        b["body_sha256"] = c["body_sha256"]
        prepare.group_instances([c, b, a])
        self.assertEqual(a["group_id"], c["group_id"])
        self.assertEqual(c["duplicate_of"], "b")
        self.assertIsNone(a["duplicate_of"])


class StageTests(unittest.TestCase):
    def test_edited_binary_and_side_channel_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            item = root / "original.elf"
            item.write_bytes(b"test")
            fc.seal(root, "inputs")
            fc.verify_stage(root, "inputs")
            item.write_bytes(b"Test")
            with self.assertRaises(ValueError):
                fc.verify_stage(root, "inputs")
            item.write_bytes(b"test")
            (root / "label.c").write_text("secret")
            with self.assertRaises(ValueError):
                fc.verify_stage(root, "inputs")

    def test_no_training_without_permission(self):
        unit = dict(id="a", project="p", revision="rev", license="MIT", split="train",
                    family="f", usage="evaluation", source_url="local:example")
        with self.assertRaisesRegex(ValueError, "usage"):
            prepare.validate_unit(unit)
        unit.update(usage="training", license="")
        with self.assertRaisesRegex(ValueError, "license"):
            prepare.validate_unit(unit)


@unittest.skipUnless(all(shutil.which(tool) for tool in ("clang", "ld.lld", "llvm-strip")) and
                     importlib.util.find_spec("elftools"),
                     "requires Clang, LLD, llvm-strip and pyelftools")
class PreparationTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.tools = fc.resolve_tools(cc="clang", ld="ld.lld", strip="llvm-strip")
        self.spec = self.root / "spec.json"
        code = self.root / "sample.c"
        code.write_text("""typedef unsigned long long u64;
u64 named_entry(u64 x, u64 y, u64 z) {return x + y + z;}
u64 named_second(u64 x, u64 y, u64 z) {return (x ^ y) + z;}
u64 ignored(u64 x, u64 y, u64 z) {return x / y + z;}
""")
        values = self.root / "vectors.json"
        suites = {"primary": [{"args": [1, 2, 3], "expected": 6}],
                  "replay": [{"args": [4, 2, 1], "expected": 7}]}
        fc.save(values, {"named_entry": suites, "named_second": suites})
        self.unit = dict(id="one", family="one", project="test", revision="v1", license="AGPL-3.0-only",
                         usage="training", split="train", source_url="local:fixture",
                         source=dict(path=code.name, sha256=fc.digest(code)),
                         vectors=dict(path=values.name, sha256=fc.digest(values)))
        fc.save(self.spec, dict(schema="neverd.function.sources.v1", units=[self.unit]))

    def build(self, name):
        out = self.root / name
        prepare.prepare(self.spec, out, self.tools, ["x86_64"], ["O1"])
        return out

    def test_expanded_native_matrix_binds_the_abi_only_in_private_truth(self):
        code = self.root / "sample.c"
        code.write_text("short reduce(int x, unsigned char y) {return (short)(x-y);}\n")
        values = self.root / "native.json"
        self.spec = self.root / "native-spec.json"
        self.unit["vectors"]["path"] = values.name
        fc.save(values, {"reduce": {"primary": [{"args": [-1, 2], "expected": -3}],
                                     "replay": [{"args": [2, 1], "expected": 1}]}})
        self.unit.update(profile="integer-lp64", families={"reduce": "scalar.difference"})
        self.unit["source"]["sha256"] = fc.digest(code)
        self.unit["vectors"]["sha256"] = fc.digest(values)
        fc.save(self.spec, dict(schema="neverd.function.sources.v1", units=[self.unit]))
        root = self.root / "expanded"
        with self.assertRaisesRegex(ValueError, "repeated"):
            prepare.prepare(self.spec, root, self.tools, ["x86_64"], ["O0", "O0"])
        prepare.prepare(self.spec, root, self.tools, ["x86_64"], ["O0", "O2"])
        private = fc.read_rows(root / "instances.jsonl")
        self.assertEqual({r["level"] for r in private}, {"O0", "O2"})
        self.assertEqual(len({r["source_id"] for r in private}), 1)
        for row in private:
            self.assertEqual(row["family_id"], "scalar.difference")
            self.assertEqual(row["contract"], {"parameters": ["int", "unsigned char"], "result": "short"})
            truth = fc.load(root / "truth" / (row["instance_id"] + ".json"))
            self.assertEqual(row["contract"], truth["contract"])
        for row in fc.read_rows(root / "inputs/instances.jsonl"):
            self.assertEqual(set(row), {"entry", "binary_sha256", "instance_id", "arch"})
        self.unit.update(families={"unknown": "wrong"})
        self.spec = self.root / "mismatched-spec.json"
        fc.save(self.spec, dict(schema="neverd.function.sources.v1", units=[self.unit]))
        with self.assertRaisesRegex(ValueError, "per-symbol"):
            self.build("mismatched")

    def test_abi_identity_strip_and_reproducibility(self):
        a, b = self.build("a"), self.build("b")
        first = fc.verify_stage(a, "corpus")
        self.assertEqual(first, fc.verify_stage(b, "corpus"))
        self.assertEqual(first["summary"]["instances"], 2)
        self.assertEqual(first["summary"]["rejected"], {"unproved-nonzero-divisor": 1})
        self.assertNotIn("named_", (a / "inputs/instances.jsonl").read_text())
        image, = (a / "inputs").glob("*.elf")
        self.assertNotIn(b"named_", image.read_bytes())
        with self.assertRaisesRegex(ValueError, "already exists"):
            self.build("a")
        # Even a genuine source row cannot borrow the truth image as the input.
        from elftools.elf.elffile import ELFFile
        original, = (a / "truth").glob("*.elf")
        with original.open("rb") as data:
            layout = prepare.dwarf.runtime_layout(ELFFile(data))
        with self.assertRaisesRegex(ValueError, "symbols or debug"):
            prepare.dwarf.verify_stripped(layout, original)
        self.assertEqual(first, fc.verify_stage(a, "corpus"))
        data = bytearray(image.read_bytes())
        data[100] ^= 1
        image.write_bytes(data)
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            fc.verify_stage(a / "inputs", "inputs")

    def test_alias_and_absent_oracle_do_not_leave_orphan_inputs(self):
        source = self.root / "sample.c"
        source.write_text(source.read_text() + 'extern __typeof(named_entry) alias_entry '
                          '__attribute__((alias("named_entry")));\n')
        values = self.root / "vectors.json"
        tables = fc.load(values)
        del tables["named_second"]
        values.write_text(json.dumps(tables))
        self.unit["source"]["sha256"] = fc.digest(source)
        self.unit["vectors"]["sha256"] = fc.digest(values)
        self.spec.write_text(json.dumps(dict(schema="neverd.function.sources.v1", units=[self.unit])))
        out = self.build("empty")
        self.assertEqual(fc.read_rows(out / "instances.jsonl"), [])
        self.assertEqual(list((out / "inputs").glob("*.elf")), [])
        reasons = {r["reason"] for r in fc.read_rows(out / "rejects.jsonl")}
        self.assertTrue({"aliased-native-entry", "no-independent-vectors"} <= reasons)

    @unittest.skipUnless(os.environ.get("NEVERD_TEST_LIBNEVERD"), "requires libneverd")
    def test_known_entry_fast_does_not_change_unlisted_image(self):
        from scripts import export_function_views as views
        corpus = self.build("corpus")
        output = self.root / "views"
        views.export(corpus / "inputs", Path(os.environ["NEVERD_TEST_LIBNEVERD"]), output, 2)
        fc.verify_stage(corpus, "corpus")
        rows = fc.read_rows(output / "views.jsonl")
        self.assertTrue(all(r["fast"] for r in rows), [r["status"]["fast"] for r in rows])
        self.assertEqual({r["status"]["fast"]["entry_source"] for r in rows},
                         {"listed", "supplied"})
