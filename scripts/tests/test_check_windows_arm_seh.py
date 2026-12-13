import struct
import tempfile
import unittest
from pathlib import Path

from scripts.check_windows_arm_seh import (BANNERS, check_result, collect_arm32,
                                            export_arm32, fixtures, profiles, stage)


class WindowsArmSehTests(unittest.TestCase):
    def test_arm_requires_alignment_and_exact_compiled_skips(self):
        lines = ["Start of exception test"]
        lines += [f"test{i}..." + ("skipped" if i in (58, 61, 62) else "succeeded")
                  for i in range(1, 91)]
        output = "\n".join([*lines, "End of exception test"])
        result = dict(stdout=output, exit_code=0, stderr="")
        self.assertEqual(check_result("xcpt4", result),
                         {"passed": 87, "skipped": [58, 61, 62]})
        for changed in (output.replace("test29...succeeded", "test29...skipped"),
                        output.replace("test62...skipped", "test62...succeeded"),
                        output.replace("test5...succeeded", "test5...failed, count = 1"),
                        output.replace("test67...", "test66...")):
            with self.assertRaises(ValueError):
                check_result("xcpt4", dict(result, stdout=changed))

    def test_require_both_cross_module_checks_and_clean_process_exit(self):
        output = "Caught Exceptions Test PASSED.\nResumed Exceptions Test PASSED.\n"
        result = dict(stdout=output, exit_code=0, stderr="")
        check_result("xframe_eh_exe", result)
        for changes in (dict(stdout=output.splitlines()[0]), dict(stdout=output * 2),
                        dict(exit_code=1), dict(stderr="unexpected"), dict(error="timeout")):
            with self.assertRaises(ValueError):
                check_result("xframe_eh_exe", dict(result, **changes))
        with self.assertRaises(ValueError):
            check_result("seh_probe", result)

    def test_native_and_guest_evidence_are_distinct(self):
        self.assertEqual(profiles(0xaa64, False), ["aarch64"])
        self.assertEqual(profiles(0xaa64, True), ["aarch64", "arm"])
        self.assertEqual(profiles(0x1c4, False), ["arm"])
        with self.assertRaises(ValueError):
            profiles(0x8664, True)

    def test_runtime_is_local_and_matches_the_selected_machine(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            target = root / "run"
            target.mkdir()
            name, files = next(fixtures(root, "arm"))
            files[0].parent.mkdir(parents=True)
            pe = b"MZ" + bytes(58) + struct.pack("<I4s", 64, b"PE\0\0")
            files[0].write_bytes(pe + struct.pack("<H", 0x1c4))
            runtime = root / "runtime" / "arm" / "vcruntime140.dll"
            runtime.parent.mkdir(parents=True)
            runtime.write_bytes(pe + struct.pack("<H", 0xaa64))
            with self.assertRaisesRegex(ValueError, "wrong machine"):
                stage(root, "arm", name, files, target, runtime_root=root / "runtime")
            self.assertFalse((target / runtime.name).exists())
            runtime.write_bytes(pe + struct.pack("<H", 0x1c4))
            record = stage(root, "arm", name, files, target, runtime_root=root / "runtime")
            self.assertEqual((target / runtime.name).read_bytes(), runtime.read_bytes())
            self.assertIn("vcruntime140.dll", record["sha256"])

    def test_portable_capture_is_complete_pinned_and_never_native_evidence(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "fixtures"
            out = Path(tmp) / "capture kit"
            for name, files in fixtures(root, "arm"):
                for path in files:
                    path.parent.mkdir(parents=True, exist_ok=True)
                    stub = b"MZ" + bytes(58) + struct.pack("<I4sH", 64, b"PE\0\0", 0x1c4)
                    path.write_bytes(stub + path.name.encode())
            export_arm32(root, out)
            self.assertEqual(len(list(out.glob("*/*.exe"))), 24)
            self.assertEqual(len(list(out.glob("*/xframe_eh_dll.dll"))), 8)
            with self.assertRaises(FileExistsError):
                export_arm32(root, out)
            with self.assertRaises(FileNotFoundError):
                collect_arm32(root, out)
            result = out / "results"
            result.mkdir()
            for i, (name, _) in enumerate(fixtures(root, "arm")):
                if name == "xcpt4":
                    lines = ["Start of exception test"]
                    for case in range(1, 91):
                        verdict = "skipped" if case in (58, 61, 62) else "passed"
                        lines.append(f"test{case}...{verdict}")
                    lines.append("End of exception test")
                else:
                    lines = BANNERS[name]
                (result / f"{i}.out").write_bytes(("\r\n".join(lines) + "\r\n").encode())
                (result / f"{i}.err").write_bytes(b"")
                (result / f"{i}.rc").write_bytes(b"0\r\n")
            report = collect_arm32(root, out)
            self.assertEqual(len(report["observations"]), 24)
            self.assertNotIn("native", report)
            self.assertNotIn("arm32_supported", report)
            (result / "2.out").write_bytes((result / "2.out").read_bytes().replace(
                b"test90...passed", b"test90...failed 1"))
            with self.assertRaises(ValueError):
                collect_arm32(root, out)
            (result / "2.out").write_bytes((result / "5.out").read_bytes())
            (out / "1/xframe_eh_dll.dll").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "mismatch"):
                collect_arm32(root, out)
