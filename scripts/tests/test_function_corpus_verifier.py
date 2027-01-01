"""Trusted, freestanding machine-code comparisons; no model outputs or host execution."""

import importlib.util
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

from scripts import function_corpus_verifier as verifier


TOOLS = {"cc": shutil.which("clang"), "ld": shutil.which("ld.lld")}
SOURCE = """typedef unsigned long long u64;
u64 f(u64 a, u64 b, u64 c) { return ((a >> (b & 31)) & 255) + c; }
"""
VECTORS = {
    "primary": [{"args": [0, 0, 1 << 63], "expected": 1 << 63},
                {"args": [1, 0, (1 << 64) - 1], "expected": 0}],
    "replay": [{"args": [65536, 16, 0], "expected": 1}],
}


@unittest.skipUnless(all(TOOLS.values()) and importlib.util.find_spec("unicorn")
                     and importlib.util.find_spec("elftools"),
                     "requires clang, ld.lld, Unicorn and pyelftools")
class FunctionVerifierTests(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = Path(directory.name)
        self.build("x86_64", "O1")

    def build(self, arch, opt):
        machine = verifier.load_machine()
        self.arch = arch
        self.elf = machine.build(TOOLS, SOURCE.replace(" f(", " original("),
                                 self.directory, arch, "original", opt)
        self.pc, = machine.Fixture(self.elf, arch).functions

    def check(self, source=SOURCE, symbol="auto", vectors=VECTORS, tools=TOOLS):
        return verifier.verify(self.elf, self.arch, self.pc, source, symbol, vectors, tools)

    def test_match_and_mask_counterexample_across_builds(self):
        for arch in ("x86_64", "aarch64"):
            for opt in ("O1", "Os"):
                with self.subTest(arch=arch, opt=opt):
                    self.build(arch, opt)
                    good = self.check(symbol="f")
                    self.assertEqual(good["status"], "match", good)
                    self.assertEqual((good["compiled"], good["checked"], good["total"]), (2, 3, 3))
                    for name, level in (("primary", "O2"), ("replay", "O1")):
                        suite = good["suites"][name]
                        self.assertEqual(suite["optimization"], level)
                        for side in ("original", "candidate"):
                            for field in ("returned", "stack_restored", "memory_unchanged", "return_matches"):
                                self.assertEqual(suite[side][field], len(VECTORS[name]))
                    bad = self.check(SOURCE.replace("& 31", "& 15"))
                    self.assertEqual(bad["status"], "mismatch", bad)
                    self.assertEqual(bad["checked"], 3)
                    case = bad["counterexample"]
                    self.assertEqual((case["side"], case["suite"], case["index"]),
                                     ("candidate", "replay", 0))
                    self.assertEqual((case["args"], case["expected"], case["actual"]),
                                     ([65536, 16, 0], 1, 0))

    def test_original_must_match_independent_expected(self):
        wrong = dict(VECTORS, primary=[{"args": [0, 0, 0], "expected": 3}])
        result = self.check(vectors=wrong)
        self.assertEqual(result["status"], "mismatch", result)
        self.assertEqual(result["counterexample"]["side"], "original")

    def test_no_linking_to_original_or_guessing_an_entry(self):
        needs_original = ("typedef unsigned long long u64; extern u64 original(u64,u64,u64);"
                          "u64 f(u64 a,u64 b,u64 c){return original(a,b,c);}")
        self.assertEqual(self.check(needs_original)["status"], "error")
        self.assertEqual(self.check(SOURCE + "int helper(void){return 0;}")["status"], "unsupported")
        self.assertEqual(self.check(symbol="missing")["status"], "unsupported")

    def test_runtime_checks_are_not_compile_success(self):
        timed = self.check(SOURCE.replace("return ((", "for (;;) {} return (("))
        self.assertEqual(timed["status"], "timeout", timed)
        self.assertGreater(timed["compiled"], 0)
        address = verifier.load_machine().DATA
        write = f"*(volatile unsigned char *){address}ULL ^= 1; return"
        changed = self.check(SOURCE.replace("return", write))
        self.assertEqual(changed["status"], "mismatch", changed)
        self.assertEqual(changed["counterexample"]["memory_offset"], 0)
        self.assertEqual(changed["suites"]["primary"]["candidate"]["return_matches"], 1)

    def test_isolated_compiler_is_exclusive_and_receives_both_levels(self):
        attempts = []

        def compiler(root, arch, source, opt):
            attempts.append((arch, opt))
            return verifier.load_machine().build(TOOLS, source, root, arch, "f", opt)

        # No host tools are passed to verify: a fallback would fail the test.
        args = (self.elf, self.arch, self.pc, SOURCE, "f", VECTORS, {})
        result = verifier.verify(*args, compile_candidate=compiler)
        self.assertEqual(result["status"], "match", result)
        self.assertEqual(attempts, [(self.arch, "O2"), (self.arch, "O1")])
        for error, status in ((ValueError("unsupported expression"), "unsupported"),
                              (FileNotFoundError("missing compiler"), "skipped"),
                              (subprocess.TimeoutExpired("test", 1), "timeout"),
                              (RuntimeError("build failed"), "error")):
            with self.subTest(error=error):
                def reject(*args):
                    raise error
                result = verifier.verify(*args, compile_candidate=reject)
                self.assertEqual(result["status"], status, result)
                self.assertEqual((result["compiled"], result["checked"], result["total"]), (0, 0, 3))

    def test_stack_restoration_is_distinct_from_normal_return(self):
        machine = verifier.load_machine()
        original = machine.Fixture(self.elf, self.arch)
        candidate = machine.Fixture(self.elf, self.arch)
        candidate.return_sp += 8  # Simulate a mismatched ABI expectation at return.
        with patch.object(machine, "Fixture", side_effect=[original, candidate]):
            result = self.check()
        self.assertEqual(result["status"], "mismatch", result)
        counts = result["suites"]["primary"]["candidate"]
        self.assertEqual((counts["returned"], counts["stack_restored"]), (1, 0))
        self.assertEqual(result["counterexample"]["side"], "candidate")

    def test_missing_dependencies_bad_inputs_and_empty_checks_do_not_pass(self):
        missing = dict(TOOLS, cc=str(self.directory / "absent"))
        self.assertEqual(self.check(tools=missing)["status"], "skipped")
        for replay in ([], VECTORS["primary"], [{"args": [1, 2], "expected": 0}],
                       [{"args": [0, 0, -1], "expected": 0}],
                       [{"args": [1, 2, 3], "expected": 1 << 64}]):
            with self.subTest(replay=replay):
                result = self.check(vectors=dict(VECTORS, replay=replay))
                self.assertEqual(result["status"], "error", result)
                self.assertEqual(result["checked"], 0)
