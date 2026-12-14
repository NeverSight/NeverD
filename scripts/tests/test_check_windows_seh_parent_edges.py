import shutil
import subprocess
import unittest

from scripts.check_windows_seh_parent_edges import parent_edge_model, verify

MODULE = """target triple = "x86_64-pc-windows-msvc19.33.0"
declare ptr @llvm.localaddress()
declare i32 @__C_specific_handler(...)
define void @parent() personality ptr @__C_specific_handler {
entry:
  %frame = call ptr @llvm.localaddress()
  call void @"?fin$0@0@parent@@"(i8 noundef 1, ptr noundef %frame)
  br label %L_bb_3
L_bb_3:
  ret void
}
define internal void @"?fin$0@0@parent@@"(i8 noundef %abnormal_termination, ptr noundef %frame_pointer) {
entry:
  br label %L_bb_3
}
"""


OPT = shutil.which("opt") or shutil.which("opt-23")


class ParentEdges(unittest.TestCase):
    def test_call_preserves_parent_frame_and_destination(self):
        model, edges = parent_edge_model(MODULE)
        self.assertEqual(len(edges), 1)
        self.assertEqual(edges[0]["parent"], "parent")
        self.assertIn("ptr %frame_pointer, ptr blockaddress(@parent, %L_bb_3)", model)
        self.assertIn("  br label %L_bb_3\nL_bb_3:", model)

    def test_local_edges_are_unchanged(self):
        local = MODULE[:-2] + "L_bb_3:\n  ret void\n}\n"
        self.assertEqual(parent_edge_model(local), (local, []))

    def test_no_repair_with_incomplete_or_conflicting_provenance(self):
        for bad in (
            MODULE + '@alias = global ptr @"?fin$0@0@parent@@"\n',
            MODULE.replace("windows-msvc", "linux-gnu"),
            MODULE.replace("@parent()", "@other()"),
            MODULE.replace("ptr noundef %frame)", "ptr noundef null)"),
            MODULE.replace("@llvm.localaddress()", "@other()"),
            MODULE.replace("L_bb_3:", "L_bb_7:"),
            MODULE.replace("L_bb_3:", "L_bb_3:\nL_bb_3:"),
            MODULE.replace("?fin$", "?filt$"),
            MODULE.replace("@__C_specific_handler", "@other"),
            MODULE.replace("L_bb_3", "unknown"),
        ):
            with self.subTest(text=bad):
                self.assertEqual(parent_edge_model(bad), (bad, []))

    @unittest.skipUnless(OPT, "requires LLVM opt")
    def test_accepts_valid_input_without_model(self):
        local = MODULE[:-2] + "L_bb_3:\n  ret void\n}\n"
        self.assertEqual(verify(local, OPT), [])

    @unittest.skipUnless(OPT, "requires LLVM opt")
    def test_llvm_rejects_raw_and_checks_the_model(self):
        self.assertNotEqual(subprocess.run(
            [OPT, "-passes=verify", "-disable-output", "-"],
            input=MODULE, text=True, capture_output=True).returncode, 0)
        self.assertEqual(len(verify(MODULE, OPT)), 1)
        with self.assertRaises(subprocess.CalledProcessError):
            verify(MODULE.replace("ret void", "ret i32 1"), OPT)
