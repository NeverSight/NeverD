import unittest

from scripts.check_windows_arm_seh import check_result, profiles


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
