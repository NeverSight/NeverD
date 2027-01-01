"""Exercise the source truth boundary with Clang, without running fixture code."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from scripts.function_corpus_source import extract_definitions


CLANG = shutil.which("clang")
BANDS = (Path(__file__).resolve().parents[2] /
         "tools/neverd-harness/examples/fast-acceptance/cases/bands.c")
HEADER = """typedef unsigned long long u64;
#define FN __attribute__((noinline, used)) u64
"""
FLAGS = ["-target", "x86_64-unknown-linux-gnu", "-ffreestanding", "-O1", "-g", "-gdwarf-4"]


@unittest.skipUnless(CLANG, "Clang is required for the source corpus")
class SourceTests(unittest.TestCase):
    def extract(self, source, flags=FLAGS):
        with tempfile.TemporaryDirectory() as path:
            root = Path(path)
            (root / "program.c").write_text(HEADER + source, encoding="utf-8")
            return extract_definitions(CLANG, root, flags)

    def test_expanded_bands_have_one_exact_definition_and_standalone_reference(self):
        baseline = None
        for arch in ("x86_64", "aarch64"):
            flags = ["-target", arch + "-unknown-linux-gnu", *FLAGS[2:]]
            rows, rejects = self.extract(BANDS.read_text(), [*flags, "-DRATE=441ULL"])
            self.assertFalse(rejects)
            self.assertEqual(set(rows), {"distance", "limit", "schedule", "window"})
            self.assertIn("441ULL", rows["distance"]["definition"])
            self.assertNotIn("FN", rows["distance"]["definition"])
            for name, row in rows.items():
                self.assertIn(name + "(", row["definition"])
                self.assertEqual(row["definition"].count("}"), 1)
                reference = row["reference"]
                self.assertNotIn(name, reference)
                self.assertNotIn("u64", reference)
                self.assertNotIn("RATE", reference)
                self.assertIn("unsigned long long f(unsigned long long a, unsigned long long b, "
                              "unsigned long long c)", reference)
                subprocess.run([CLANG, *flags, "-Werror", "-x", "c", "-fsyntax-only", "-"],
                               input=reference, text=True, check=True)
            if baseline is not None:
                self.assertEqual(rows, baseline)
            baseline = rows

    def test_normalization_tracks_parameter_identity_not_spelling(self):
        rows, rejects = self.extract("""
typedef unsigned long uint64_t;
uint64_t first(uint64_t a, uint64_t b, uint64_t c);
uint64_t first(uint64_t c, uint64_t a, uint64_t b) {return (c+a)^b;}
FN second(u64 left, u64 right, u64 tail) { return ((left + right) ^ tail); }
FN third(u64 x, u64 y, u64 z) { return (x + z) ^ y; }
""")
        self.assertFalse(rejects)
        self.assertEqual(rows["first"]["normalized"], rows["second"]["normalized"])
        self.assertNotEqual(rows["first"]["normalized"], rows["third"]["normalized"])
        self.assertIn("(a + b)", rows["first"]["reference"])

    def test_refuse_outside_the_fixed_pure_subset_without_losing_valid_siblings(self):
        rows, rejects = self.extract("""
#define ARGS (u64 x, u64 y, u64 z)
extern u64 elsewhere ARGS;
extern u64 global;
FN constant_divisor ARGS { if (x && !y) return ~x / 7; else return z % 33; }
FN safe_shift ARGS { return (x << (y & 63)) ^ (z >> 17); }
FN bad_shift ARGS { return x >> y; }
FN wide_shift ARGS { return x << (y & 127); }
FN unsafe_divisor ARGS { return x % z; }
FN missing_path ARGS { if (x) return z; }
FN dependency ARGS { return elsewhere(x, y, z); }
FN global_read ARGS { return global; }
FN mutates ARGS { return ++x; }
FN signed_math ARGS { return (1 << 31) + x; }
FN narrow(unsigned x, u64 y, u64 z) { return x; }
FN variadic(u64 x, u64 y, u64 z, ...) { return y; }
FN pointer(u64 *x, u64 y, u64 z) { return *x; }
int truncate ARGS { return x; }
__attribute__((ms_abi)) u64 different_abi ARGS { return x; }
""")
        self.assertEqual(set(rows), {"constant_divisor", "safe_shift"})
        self.assertEqual(set(rejects), {"bad_shift", "wide_shift", "unsafe_divisor", "missing_path",
                                       "dependency", "global_read", "mutates", "signed_math",
                                       "narrow", "variadic", "pointer", "truncate", "different_abi"})

    def test_broken_units_are_not_partial_truth(self):
        definition = "FN duplicate(u64 x, u64 y, u64 z) {return x;}\n"
        for source in (definition * 2, '#include "nonexistent-input.h"\n'):
            with self.subTest(source=source), self.assertRaises(ValueError):
                self.extract(source)
