"""Checks for the Windows EH comparisons, including their reference runs."""
from collections import Counter
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

from scripts import replay_windows_pe32_sources as legacy
from scripts import replay_windows_pe_sources as replay
from scripts.tests.test_check_windows_registration_eh import pe32_image


def image(label: str, dll: bool, *, x64: bool = False) -> bytes:
    data = bytearray(pe32_image(label.encode()))
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if x64:
        struct.pack_into("<H", data, pe + 4, 0x8664)
        struct.pack_into("<H", data, pe + 24, 0x20B)
    if dll:
        struct.pack_into("<H", data, pe + 22, 0x2000)
    return bytes(data)


class WindowsSourceReplayTests(unittest.TestCase):
    def test_pe32_entry_point_keeps_its_default_architecture(self):
        self.assertEqual(list(legacy.cases()), list(replay.cases("x86")))
        directory = self.roots["original"]
        name = self.files[self.program + ".exe"].as_posix()
        self.assertEqual(legacy.digests(directory, [name]),
                         replay.digests(directory, [name], "x86"))
        with self.assertRaises(ValueError):
            list(replay.cases("unknown"))

    def test_all_toolsets_and_sidecars_are_required(self):
        rows = list(replay.cases())
        self.assertEqual(Counter(name for name, _ in rows),
                         {"seh_probe": 16, "cxx_eh_probe": 16, "nested_collided": 16,
                          "xcpt4": 12, "xframe_eh_exe": 12})
        self.assertEqual(len({path for _, files in rows for path in files.values()}), 84)

    def test_x64_has_both_msvc_handlers_and_only_fh3_for_clang_cl(self):
        rows = list(replay.cases("x86_64"))
        self.assertEqual(Counter(program for program, _ in rows),
                         {"seh_probe": 28, "cxx_eh_probe": 28, "nested_collided": 28,
                          "xcpt4": 24, "xframe_eh_exe": 24})
        paths = {path for _, files in rows for path in files.values()}
        self.assertEqual(len(paths), 156)
        self.assertEqual(sum("fh4" in p.parts for p in paths), 72)
        self.assertTrue(all("x86_64" in p.parts and "-x86_64-" in p.name for p in paths))
        self.assertTrue(all("fh3" in p.parts for p in paths if "clang-cl" in p.parts))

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

    def test_both_x64_runtimes_and_the_companion_must_match_the_program(self):
        files = next(files for program, files in replay.cases("x86_64")
                     if program == self.program and "fh4" in files[program + ".exe"].parts)
        for side, root in self.roots.items():
            for rel in files.values():
                (root / rel).parent.mkdir(parents=True, exist_ok=True)
                (root / rel).write_bytes(image(side, rel.suffix == ".dll", x64=True))
        runtime_1 = self.runtime.with_name("eh-runtime.dll")
        self.runtime.write_bytes(image("runtime", True, x64=True))
        runtime_1.write_bytes(image("extra", True, x64=True))

        def compare():
            return replay.compare(self.program, files, self.roots, self.runtime, [], {}, 10,
                                  arch="x86_64", runtime_1=runtime_1)

        with patch.object(replay, "run_image", return_value=self.good) as execute:
            record = compare()
            self.assertTrue(record["passed"], record)
            self.assertEqual(execute.call_count, 3)
            for side in self.roots:
                self.assertEqual(set(record[side]["sha256"]),
                                 {*files, "vcruntime140.dll", "vcruntime140_1.dll"})
        companion = self.roots["llvm_c"] / files["xframe_eh_dll.dll"]
        for path in (runtime_1, self.runtime, companion):
            original = path.read_bytes()
            for offset, wrong in ((4, 0x14C), (24, 0x10B), (22, 0)):
                with self.subTest(path=path, offset=offset), patch.object(replay, "run_image") as execute:
                    data = bytearray(original)
                    struct.pack_into("<H", data, struct.unpack_from("<I", data, 0x3C)[0] + offset, wrong)
                    path.write_bytes(data)
                    self.assertFalse(compare()["passed"])
                    execute.assert_not_called()
            path.write_bytes(original)

    def test_runtime_cannot_change_between_the_three_copies(self):
        copy = replay.shutil.copyfile

        def update(source, destination):
            copy(source, destination)
            if source == self.runtime and destination.parent.name == "original":
                self.runtime.write_bytes(image("new runtime", True))

        with (patch.object(replay.shutil, "copyfile", side_effect=update),
              patch.object(replay, "run_image", return_value=self.good) as run):
            record = self.compare()
            self.assertFalse(record["passed"])
            self.assertIn("vcruntime140.dll changed", record["error"])
            run.assert_not_called()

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
            replay.check_outcome("xcpt4", dict(self.good, stdout=output), "x86_64")
        x64 = output
        for number in skipped[1:]:
            x64 = x64.replace(f"test{number}...skipped", f"test{number}...succeeded")
        replay.check_outcome("xcpt4", dict(self.good, stdout=x64), "x86_64")
        with self.assertRaises(ValueError):
            replay.check_outcome("xcpt4", dict(self.good, stdout=x64))
        with self.assertRaises(ValueError):
            replay.check_outcome("xcpt4", dict(self.good, stdout=output.replace(
                "test78...", "test78...filter entered...unexpected exception...")))
