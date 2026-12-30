"""Checks for the PE32 whole-program comparison, including its reference run."""
from collections import Counter
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

from scripts import replay_windows_pe32_sources as replay
from scripts.tests.test_check_windows_registration_eh import pe32_image


def image(label: str, dll: bool) -> bytes:
    data = bytearray(pe32_image(label.encode()))
    if dll:
        struct.pack_into("<H", data, struct.unpack_from("<I", data, 0x3C)[0] + 22, 0x2000)
    return bytes(data)


class PE32SourceReplayTests(unittest.TestCase):
    def test_all_toolsets_and_sidecars_are_required(self):
        rows = list(replay.cases())
        self.assertEqual(Counter(name for name, _ in rows),
                         {"seh_probe": 16, "cxx_eh_probe": 16, "nested_collided": 16,
                          "xcpt4": 12, "xframe_eh_exe": 12})
        self.assertEqual(len({path for _, files in rows for path in files.values()}), 84)

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.roots = {side: Path(tmp.name) / side for side in ("original", "high_c", "llvm_c")}
        self.program = "xframe_eh_exe"
        self.files = next(files for program, files in replay.cases() if program == self.program)
        self.dll = self.files["xframe_eh_dll.dll"]
        for side, root in self.roots.items():
            for file in self.files.values():
                path = root / file
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(image(side, path.suffix == ".dll"))
        self.runtime = Path(tmp.name) / "runtime.dll"
        self.runtime.write_bytes(image("runtime", True))
        self.good = {"exit_code": 0, "stdout": replay.BANNERS[self.program] + "\n",
                     "stderr": "", "stdout_sha256": "out", "stderr_sha256": "err"}

    def compare(self):
        return replay.compare(self.program, self.files, self.roots, self.runtime, [], {}, 10)

    def test_only_the_relevant_dll_and_runtime_are_staged(self):
        seen = []

        def execute(path, *_args, **options):
            self.assertTrue(options["stream_digests"])
            self.assertEqual(path.name, "xframe_eh_exe.exe")
            seen.append(path.parent.name)
            self.assertEqual((path.parent / "xframe_eh_dll.dll").read_bytes(), image(seen[-1], True))
            self.assertEqual((path.parent / "vcruntime140.dll").read_bytes(), self.runtime.read_bytes())
            return self.good

        with patch.object(replay, "run_image", side_effect=execute):
            record = self.compare()
        self.assertTrue(record["passed"], record)
        self.assertEqual(seen, ["original", "high_c", "llvm_c"])
        self.assertEqual(set(record["llvm_c"]["sha256"]), {*self.files, "vcruntime140.dll"})

    def test_missing_mislabelled_or_copied_dependency_stops_before_execution(self):
        dll = self.roots["llvm_c"] / self.dll
        dll.unlink()
        for data in (None, image("wrong kind", False), image("original", True)):
            if data:
                dll.write_bytes(data)
            with self.subTest(data=data), patch.object(replay, "run_image") as execute:
                self.assertFalse(self.compare()["passed"])
                execute.assert_not_called()

    def test_an_invalid_original_cannot_be_a_reference(self):
        bad = dict(self.good, stdout="test failed\n")
        with patch.object(replay, "run_image", return_value=bad) as execute:
            record = self.compare()
        self.assertFalse(record["passed"])
        self.assertEqual(execute.call_count, 1)

    def test_one_tree_cannot_stand_in_for_both_projections(self):
        self.roots["llvm_c"] = self.roots["high_c"]
        with patch.object(replay, "run_image") as execute:
            record = self.compare()
            self.assertFalse(record["passed"])
            self.assertIn("same file", record["error"])
            execute.assert_not_called()

    def test_normalized_text_does_not_hide_changed_bytes(self):
        for key in ("stdout_sha256", "stderr_sha256"):
            results = [self.good, self.good, dict(self.good, **{key: "different"})]
            with self.subTest(key=key), patch.object(replay, "run_image", side_effect=results):
                record = self.compare()
                self.assertFalse(record["passed"])
                self.assertIn(key, record["error"])

    def test_input_changed_by_a_run_is_rejected(self):
        def change(path, *_args, **_kwargs):
            path.with_name("xframe_eh_dll.dll").write_bytes(image("changed", True))
            return self.good

        with patch.object(replay, "run_image", side_effect=change):
            self.assertIn("changed during execution", self.compare()["error"])

    def test_xcpt4_checks_every_line_even_if_the_exit_code_is_zero(self):
        skipped = [29, 58, 61, 87, 89]
        lines = [f"test{i}...{'skipped' if i in skipped else 'succeeded'}" for i in range(1, 91)]
        output = "\n".join(["Start of exception test", *lines, "End of exception test"])
        replay.check_outcome("xcpt4", dict(self.good, stdout=output))
        with self.assertRaises(ValueError):
            replay.check_outcome("xcpt4", dict(self.good, stdout=output.replace(
                "test78...", "test78...filter entered...unexpected exception...")))
