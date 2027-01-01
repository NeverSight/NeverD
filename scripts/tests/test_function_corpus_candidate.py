"""Restricted-expression grammar and opt-in offline compiler exercise."""

import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from scripts import function_corpus_candidate as candidate
from scripts import function_corpus_verifier as verifier


IMAGE = os.environ.get("NEVERD_CORPUS_DOCKER_IMAGE")
PIN = "sha256:" + "a" * 64
WINDOW = "((a >> (b & 31)) & 255) + c"


class CandidateTests(unittest.TestCase):
    def test_unsigned_subset_preserves_precedence(self):
        self.assertEqual(candidate.expression(WINDOW), "(((a >> (b & 31ULL)) & 255ULL) + c)")
        self.assertEqual(candidate.expression("a + b * c << 0x10"), "((a + (b * c)) << 16ULL)")
        self.assertIn("18446744073709551615ULL", candidate.expression("a < b ? c : 0xffffffffffffffffULL"))

    def test_nonexpressions_and_unsafe_operations_never_reach_docker(self):
        with patch.object(subprocess, "run") as invoke:
            compile_one = candidate.compiler(PIN)
            for text in ("", "return a;", "#include <x>", "// x\na", "a /*ignore*/ + b", "a -", "a--",
                         "a; } int g(){ return 0;", "a++", "a / b", "a % b", "a = 1", "a << 64",
                         "a >> b", "a >> (b & 64)", "a >> (b & 31 | c)", "sizeof(a)", "f(a)", "a(b)",
                         "b[0]", "*a", "&a", "c ? a", "a:b", '"abc"', "1" * 600, "1 << -2",
                         "18446744073709551616", "01", "а", "a\x00", "(" * 40 + "a"):
                with self.subTest(text=text), self.assertRaises(ValueError):
                    compile_one(Path("."), "x86_64", text, "O2")
            for pin in ("tag:latest", "sha256:abcd", "repo@" + PIN):
                with self.assertRaises(ValueError):
                    candidate.compiler(pin)
            invoke.assert_not_called()

    def test_remote_daemon_and_declared_image_volumes_are_refused(self):
        for endpoint, volumes in ((b"tcp://host", b"null"), (b"unix:///local", b'{"/extra":{}}')):
            with self.subTest(endpoint=endpoint), patch.object(subprocess, "run") as invoke:
                invoke.side_effect = [subprocess.CompletedProcess([], 0, endpoint),
                                      subprocess.CompletedProcess([], 0, PIN.encode() + b" " + volumes)]
                with self.assertRaises(FileNotFoundError):
                    candidate.compiler(PIN)(Path("."), "x86_64", "a", "O1")
                self.assertEqual(invoke.call_count, 1 if endpoint.startswith(b"tcp") else 2)

    @patch.object(candidate, "load_machine",
                  return_value=SimpleNamespace(flags=lambda arch: [], STRICT=[]))
    def test_timeout_removes_only_issued_container(self, _machine):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            cid = "d" * 64
            def run(args, **kwargs):
                if "context" in args:
                    return subprocess.CompletedProcess(args, 0, b"unix:///var/run/docker.sock\n")
                if "inspect" in args:
                    return subprocess.CompletedProcess(args, 0, (PIN + " null\n").encode())
                if "run" in args:
                    self.assertIn("--pull=never", args)
                    self.assertIn("--network=none", args)
                    self.assertIn("--read-only", args)
                    self.assertIn("--cap-drop=ALL", args)
                    self.assertIn("--security-opt=no-new-privileges", args)
                    self.assertIn("--user=65534:65534", args)
                    self.assertIn(b"return (a + b);", kwargs["input"])
                    self.assertNotIn("a + b", " ".join(args))
                    Path(args[args.index("--cidfile") + 1]).write_text(cid)
                    raise subprocess.TimeoutExpired(args, 30)
                self.assertEqual(args[-3:], ["rm", "-f", cid])
                return subprocess.CompletedProcess(args, 0)

            with patch.object(subprocess, "run", side_effect=run) as invoke:
                with self.assertRaises(subprocess.TimeoutExpired):
                    candidate.compiler(PIN)(root, "aarch64", "a + b", "O1")
                self.assertEqual(invoke.call_args.args[0][-3:], ["rm", "-f", cid])


@unittest.skipUnless(IMAGE, "set NEVERD_CORPUS_DOCKER_IMAGE to a reviewed local Docker image ID")
class CandidateDockerTests(unittest.TestCase):
    def test_mask_counterexample_in_isolated_build(self):
        machine = verifier.load_machine()
        compile_one = candidate.compiler(IMAGE)
        tools = {"cc": shutil.which("clang"), "ld": shutil.which("ld.lld")}
        source = ("typedef unsigned long long u64; u64 original(u64 a,u64 b,u64 c)"
                  "{return ((a >> (b & 31)) & 255) + c;}")
        vectors = {"primary": [{"args": [3, 0, 5], "expected": 8}],
                   "replay": [{"args": [65536, 16, 0], "expected": 1}]}
        for arch in ("x86_64", "aarch64"):
            with self.subTest(arch=arch), TemporaryDirectory() as tmp:
                elf = machine.build(tools, source, Path(tmp), arch, "original", "O1")
                pc, = machine.Fixture(elf, arch).functions
                for mask, expected in (("31", "match"), ("15", "mismatch")):
                    result = verifier.verify(elf, arch, pc, WINDOW.replace("31", mask), "f",
                                             vectors, {}, compile_candidate=compile_one)
                    self.assertEqual(result["status"], expected, result)
                    self.assertEqual(result["checked"], 2)
                    if expected == "mismatch":
                        self.assertEqual(result["counterexample"]["actual"], 0)
