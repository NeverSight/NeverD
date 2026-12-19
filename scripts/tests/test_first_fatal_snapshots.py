"""CI regressions for the original 741 KMP failure receipt shapes."""

import io
import json
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
from unittest import mock
import xml.etree.ElementTree as ET

from scripts import collect_first_fatal_snapshots as collector


OWNER = "NeverDSemanticTests"


class OriginalCTestCommandTests(unittest.TestCase):
    @staticmethod
    def windows_command(function="x86sww_deepnest"):
        # Main 34631601930/a1, Windows full artifact 10278829154. These are
        # the retained inventory command arguments, not a locally run command.
        return [
            "C:/Program Files/CMake/bin/cmake.exe",
            "-D", "TEST_EXECUTABLE=D:/a/NeverD/NeverD/build-ci/bin/NeverDSwitchXformTests.exe",
            "-D", "TEST_EXECUTOR=",
            "-D", "TEST_FILTER=SwXform4/X86SwXformRT.Verify/" + function,
            "-D", "TEST_XML_OUTPUT=",
            "-D", "TEST_EXTRA_ARGS=",
            "-P", "C:/Program Files/CMake/share/cmake-4.4/Modules/GoogleTest/LaunchTest.cmake",
        ]

    def test_original_linux_direct_commands_keep_their_owned_filters(self):
        for suite, function in (("X64", "x64o105_kmp"), ("X86", "x86o105_kmp")):
            gtest = f"OptStress105/{suite}OptStress105RT.Verify/{function}"
            # Normalize only the runner checkout prefix; keep the owned command arguments.
            command = ["/build-ci/bin/NeverDSemanticTests",
                       "--gtest_filter=" + gtest, "--gtest_also_run_disabled_tests"]
            with self.subTest(function=function):
                self.assertEqual(collector.command_filter({"command": command}, OWNER), gtest)

    def test_original_windows_wrappers_keep_both_owned_filters(self):
        for function in ("x86sww_deepnest", "x86sww_chained"):
            with self.subTest(function=function):
                self.assertEqual(
                    collector.command_filter({"command": self.windows_command(function)},
                                             "NeverDSwitchXformTests"),
                    "SwXform4/X86SwXformRT.Verify/" + function)

    def test_matching_filter_cannot_substitute_another_test_executable(self):
        direct = {"command": ["/build/NeverDOtherTests", "--gtest_filter=Example.Case"]}
        self.assertIsNone(collector.command_filter(direct, OWNER))
        wrapper = self.windows_command()
        wrapper[2] = "TEST_EXECUTABLE=D:/build/NeverDOtherTests.exe"
        self.assertIsNone(collector.command_filter({"command": wrapper}, "NeverDSwitchXformTests"))

    def test_duplicate_or_conflicting_filters_are_rejected(self):
        for second in ("Example.Case", "Example.Other"):
            direct = ["/build/NeverDSemanticTests", "--gtest_filter=Example.Case",
                      "--gtest_filter=" + second]
            with self.subTest(second=second):
                self.assertIsNone(collector.command_filter({"command": direct}, OWNER))
        wrapper = self.windows_command()
        wrapper[10] = wrapper[6]  # Duplicate TEST_FILTER, not TEST_EXTRA_ARGS.
        self.assertIsNone(collector.command_filter({"command": wrapper}, "NeverDSwitchXformTests"))
        wrapper = self.windows_command()
        wrapper[10] = "TEST_EXTRA_ARGS=--gtest_filter=Example.Other"
        self.assertIsNone(collector.command_filter({"command": wrapper}, "NeverDSwitchXformTests"))

    def test_unobserved_wrapper_launch_contracts_are_rejected(self):
        for index, value in ((0, "other.exe"), (1, "-U"),
                             (4, "TEST_EXECUTOR=other.exe"),
                             (12, "C:/Other/LaunchTest.cmake")):
            wrapper = self.windows_command()
            wrapper[index] = value
            with self.subTest(index=index):
                self.assertIsNone(collector.command_filter({"command": wrapper},
                                                          "NeverDSwitchXformTests"))
        self.assertIsNone(collector.command_filter({"command": []}, OWNER))


def junit(name, status="fail", child="failure", message="Failed"):
    root = ET.Element("testsuite", {
        "tests": "1", "failures": str(int(child == "failure")),
        "disabled": str(int(status == "disabled")), "skipped": str(int(child == "skipped")),
    })
    case = ET.SubElement(root, "testcase", {"name": name, "status": status})
    properties = ET.SubElement(case, "properties")
    ET.SubElement(properties, "property", {"name": "cmake_labels", "value": OWNER})
    if child:
        ET.SubElement(case, child, {"message": message})
    return root


class OriginalCTestFailureReceiptTests(unittest.TestCase):
    def test_741_parameterized_failures_retain_their_actual_failed_state(self):
        # Original Main 34631601930/a1, Linux, CTest 10983/10986. The FAILED
        # parameter suffixes/durations below are copied from its JUnit stdout.
        # New observation runs use CTest verbose output, which adds the id.
        for target, number, duration in (("x64", 10983, 108), ("x86", 10986, 75)):
            with self.subTest(target=target):
                suite = "X64" if target == "x64" else "X86"
                function = target + "o105_kmp"
                gtest = f"OptStress105/{suite}OptStress105RT.Verify/{function}"
                param = "OptStress105/" + function
                name = gtest + "  # GetParam() = " + param
                raw = (f"{number}: [ RUN      ] {gtest}\n"
                       f"{number}: [  FAILED  ] {gtest}, where GetParam() = {param} ({duration} ms)\n"
                       f"{number}: [  PASSED  ] 0 tests.\n"
                       f"{number}: [  FAILED  ] 1 test, listed below:\n"
                       f"{number}: [  FAILED  ] {gtest}, where GetParam() = {param}\n")
                result = collector.audit_execution(junit(name), raw, {"name": name}, gtest, OWNER, 8)
                self.assertEqual(result["semantic_outcome"], "failed")
                self.assertEqual(result["errors"], [])
                self.assertEqual(len(result["raw_completions"]), 1)
                self.assertEqual(result["raw_completions"][0][3], param)

    def test_normal_pass_uses_run_status_and_ok_completion(self):
        gtest = "Example.ActualPass"
        raw = f"1: [ RUN      ] {gtest}\n1: [       OK ] {gtest} (1 ms)\n"
        result = collector.audit_execution(junit(gtest, "run", None), raw,
                                           {"name": gtest}, gtest, OWNER, 0)
        self.assertEqual(result["semantic_outcome"], "passed")
        self.assertEqual(result["errors"], [])

    def test_explicit_notrun_skip_stays_skipped(self):
        gtest = "Example.Skipped"
        raw = f"1: [ RUN      ] {gtest}\n1: [  SKIPPED ] {gtest} (0 ms)\n"
        result = collector.audit_execution(
            junit(gtest, "notrun", "skipped", "SKIP_REGULAR_EXPRESSION_MATCHED"),
            raw, {"name": gtest}, gtest, OWNER, 0)
        self.assertEqual(result["semantic_outcome"], "skipped")
        self.assertIn("selected registration was skipped", result["errors"])

    def test_contradictory_status_and_failure_child_are_rejected(self):
        with self.assertRaises(ValueError):
            collector.audit_execution(junit("Example.Bad", "run"), "",
                                       {"name": "Example.Bad"}, "Example.Bad", OWNER, 8)

    def test_failed_xml_cannot_be_accepted_with_an_ok_ending(self):
        gtest = "Example.Failed"
        raw = f"1: [ RUN      ] {gtest}\n1: [       OK ] {gtest} (1 ms)\n"
        result = collector.audit_execution(junit(gtest), raw, {"name": gtest}, gtest, OWNER, 8)
        self.assertEqual(result["semantic_outcome"], "failed")
        self.assertIn("raw GTest completion identity/state differs from XML", result["errors"])

    def test_failed_xml_cannot_be_accepted_with_zero_ctest_exit(self):
        gtest = "Example.Failed"
        raw = f"1: [ RUN      ] {gtest}\n1: [  FAILED  ] {gtest} (1 ms)\n"
        result = collector.audit_execution(junit(gtest), raw, {"name": gtest}, gtest, OWNER, 0)
        self.assertIn("failed XML and CTest exit status differ", result["errors"])

    def test_other_test_completion_is_rejected(self):
        gtest = "Example.Failed"
        raw = f"1: [ RUN      ] {gtest}\n1: [  FAILED  ] Example.Other (1 ms)\n"
        result = collector.audit_execution(junit(gtest), raw, {"name": gtest}, gtest, OWNER, 8)
        self.assertIn("raw GTest completion identity/state differs from XML", result["errors"])


class DiagnosticSupervisorTests(unittest.TestCase):
    def test_outer_allowance_preserves_the_existing_native_timeout(self):
        for native in (120, 600):
            test = {"properties": [{"name": "TIMEOUT", "value": native}]}
            self.assertEqual(collector.execution_timeout(test), native + 600)
        with self.assertRaises(ValueError):
            collector.execution_timeout({"properties": []})

    def test_timeout_retains_actual_return_code_and_records_cleanup(self):
        process = mock.Mock(returncode=-9)
        process.wait.side_effect = [subprocess.TimeoutExpired(["ctest"], 60), -9]
        with mock.patch.object(collector.subprocess, "Popen", return_value=process), \
                mock.patch.object(collector, "terminate_group", return_value=[]) as terminate:
            result = collector.run_bounded(["ctest"], io.BytesIO(), io.BytesIO(), timeout=60)
        self.assertTrue(result["timed_out"])
        self.assertEqual(result["returncode"], -9)
        self.assertEqual(result["cleanup_errors"], [])
        terminate.assert_called_once_with(process)
        process.wait.assert_has_calls([mock.call(timeout=60), mock.call(timeout=10)])

    def test_unfinished_cleanup_is_explicitly_incomplete(self):
        process = mock.Mock(returncode=None)
        process.wait.side_effect = [subprocess.TimeoutExpired(["ctest"], 60),
                                    subprocess.TimeoutExpired(["ctest"], 10)]
        with mock.patch.object(collector.subprocess, "Popen", return_value=process), \
                mock.patch.object(collector, "terminate_group", return_value=[]):
            result = collector.run_bounded(["ctest"], io.BytesIO(), io.BytesIO(), timeout=60)
        self.assertTrue(result["timed_out"])
        self.assertIsNone(result["returncode"])
        self.assertTrue(result["cleanup_errors"])


class CTestStartupAllowanceTests(unittest.TestCase):
    def collect(self, *, discovery_seconds=356.927, execution_seconds=264.001,
                discovered_native_timeout=120):
        """Run the collector with virtual subprocess time; launch no programs."""
        gtest = "OptStress105/X64OptStress105RT.Verify/x64o105_kmp"
        test = {"name": gtest, "config": "Release",
                "command": ["/build/bin/" + OWNER, "--gtest_filter=" + gtest],
                "properties": [{"name": "LABELS", "value": [OWNER]},
                               {"name": "TIMEOUT", "value": 120}]}
        selected = {**test, "properties": [{"name": "LABELS", "value": [OWNER]},
                                           {"name": "TIMEOUT", "value": discovered_native_timeout}]}
        now, calls, terminated = [0.0], [], []
        with tempfile.TemporaryDirectory() as root:
            folder = Path(root) / "capture"

            def launch(command, *, stdout, **kwargs):
                discovery = "--show-only=json-v1" in command
                delay = discovery_seconds if discovery else execution_seconds
                call = {"command": command, "waits": [], "environment": kwargs.get("env")}
                calls.append(call)
                process = mock.Mock(returncode=None)

                def wait(*, timeout):
                    call["waits"].append(timeout)
                    if process.returncode is not None:
                        return process.returncode
                    now[0] += min(delay, timeout)
                    if delay > timeout:
                        raise subprocess.TimeoutExpired(command, timeout)
                    if discovery:
                        stdout.write(json.dumps({"tests": [selected]}).encode("utf-8"))
                        process.returncode = 0
                    else:
                        raw = (f"1: [ RUN      ] {gtest}\n"
                               f"1: [  FAILED  ] {gtest} (250 ms)\n")
                        ET.ElementTree(junit(gtest)).write(folder / "results.xml")
                        (folder / "ctest.log").write_text(raw, encoding="utf-8")
                        stdout.write(raw.encode("utf-8"))
                        process.returncode = 8
                    return process.returncode

                process.wait.side_effect = wait
                return process

            def terminate(process):
                terminated.append(process)
                process.returncode = -9
                return []

            with mock.patch.object(collector.subprocess, "Popen", side_effect=launch), \
                    mock.patch.object(collector.time, "monotonic", side_effect=lambda: now[0]), \
                    mock.patch.object(collector, "terminate_group", side_effect=terminate):
                result = collector.collect_case(Path(root) / "build", folder, test, gtest, OWNER)
            self.assertEqual(collector.read_json(folder / "outcome.json"), json.loads(json.dumps(result)))
            self.assertEqual(test["properties"][-1], {"name": "TIMEOUT", "value": 120})
            exit_path = folder / "ctest-exit-status.txt"
            retained_exit = exit_path.read_text() if exit_path.exists() else None
            return result, calls, len(terminated), retained_exit

    def test_observed_slow_startup_reaches_original_native_failure_audit(self):
        result, calls, killed, retained_exit = self.collect()
        self.assertEqual([call["waits"] for call in calls], [[600], [720]])
        self.assertGreater(result["discovery_supervision"]["elapsed_seconds"], 300)
        self.assertGreater(result["execution_supervision"]["elapsed_seconds"], 260)
        self.assertEqual(result["semantic_outcome"], "failed")
        self.assertEqual(result["execution_audit"]["errors"], [])
        self.assertEqual(result["ctest_exit"], 8)
        self.assertEqual(retained_exit, "8\n")
        self.assertEqual(killed, 0)
        self.assertEqual(len(calls), 2)
        self.assertTrue(all(call["command"][0] == "ctest" for call in calls))
        self.assertTrue(all("--timeout" not in call["command"] for call in calls))
        self.assertEqual(calls[1]["environment"]["NEVERD_CI_FAILURE_SNAPSHOT_FUNCTION"], "x64o105_kmp")
        # Simulated command results supply no native fixture or graph. The
        # collector must retain that capture error even after the native audit.
        self.assertTrue(result["errors"])

    def test_exhausted_discovery_budget_cannot_start_native_execution(self):
        result, calls, killed, retained_exit = self.collect(discovery_seconds=601)
        self.assertEqual(len(calls), 1)
        self.assertEqual(calls[0]["waits"], [600, 10])
        self.assertTrue(result["discovery_supervision"]["timed_out"])
        self.assertEqual(result["discovery_exit"], -9)
        self.assertEqual(result["semantic_outcome"], "unavailable")
        self.assertEqual(result["errors"], ["CTest discovery failed"])
        self.assertNotIn("execution_supervision", result)
        self.assertEqual(killed, 1)
        self.assertIsNone(retained_exit)

    def test_exhausted_execution_budget_retains_original_killed_status(self):
        result, calls, killed, retained_exit = self.collect(execution_seconds=721)
        self.assertEqual(calls[1]["waits"], [720, 10])
        self.assertTrue(result["execution_supervision"]["timed_out"])
        self.assertEqual(result["semantic_outcome"], "supervisor_timeout")
        self.assertEqual(result["ctest_exit"], -9)
        self.assertEqual(retained_exit, "-9\n")
        self.assertEqual(killed, 1)
        self.assertTrue(result["errors"])
        self.assertNotIn("execution_audit", result)

    def test_startup_allowance_does_not_accept_changed_native_timeout(self):
        result, calls, killed, retained_exit = self.collect(discovered_native_timeout=600)
        self.assertEqual(len(calls), 1)
        self.assertEqual(killed, 0)
        self.assertEqual(result["semantic_outcome"], "unavailable")
        self.assertIn("CTest selection does not exactly match the retained inventory row", result["errors"])
        self.assertNotIn("execution_supervision", result)
        self.assertIsNone(retained_exit)


class BatchedDiscoveryTests(unittest.TestCase):
    def rows(self):
        return [{"name": f"Suite.Named.Verify/{name}", "config": "Release",
                 "command": ["/build/bin/" + OWNER, "--gtest_filter=" + name],
                 "properties": [{"name": "LABELS", "value": [OWNER]},
                                {"name": "TIMEOUT", "value": 120}]}
                for name in ("first", "second")]

    def discover(self, expected, observed):
        def discover(command, stdout, stderr, *, timeout):
            self.assertEqual(timeout, collector.CTEST_STARTUP_ALLOWANCE_SECONDS)
            stdout.write(json.dumps({"tests": observed}).encode())
            return {"timed_out": False, "returncode": 0}

        with tempfile.TemporaryDirectory() as root, \
                mock.patch.object(collector, "run_bounded", side_effect=discover) as run:
            folder = Path(root)
            receipt = collector.discover_cases(folder, folder, expected, OWNER)
            run.assert_called_once()
            return receipt

    def test_one_discovery_keeps_two_exact_names_and_owner(self):
        expected = self.rows()
        receipt = self.discover(expected, list(reversed(expected)))
        self.assertNotIn("error", receipt)
        command = receipt["command"]
        self.assertEqual(command[command.index("--label-regex") + 1], "^" + OWNER + "$")
        expr = command[command.index("--tests-regex") + 1]
        self.assertEqual(expr, r"^(Suite\.Named\.Verify/first|Suite\.Named\.Verify/second)$")

    def test_standalone_build_keeps_its_root_selection(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "unittests" / "semantic").mkdir(parents=True)
            command = collector.ctest_selection(root, ["first"], OWNER)
            self.assertEqual(command[command.index("--test-dir") + 1], str(root))

    def test_missing_extra_duplicate_changed_command_and_timeout_fail_closed(self):
        a, b = self.rows()
        alternatives = ([a], [a, b, {**b, "name": "extra"}], [a, a],
                        [a, {**b, "command": ["other"]}],
                        [a, {**b, "properties": [*b["properties"][:-1],
                                                 {"name": "TIMEOUT", "value": 600}]}])
        for observed in alternatives:
            with self.subTest(observed=observed):
                self.assertIn("error", self.discover([a, b], observed))


    def test_main_launches_each_case_with_its_own_capture_and_timeout(self):
        jobs = collector.CASES["Linux"]
        rows = [{**row, "name": name,
                 "command": ["/build/bin/" + owner, "--gtest_filter=" + name]}
                for row, (name, owner) in zip(self.rows(), jobs)]

        for mismatch in (False, True):
            with self.subTest(mismatch=mismatch), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                inventory, output = root / "inventory.json", root / "capture"
                semantic = root / "unittests" / "semantic"
                semantic.mkdir(parents=True)
                (semantic / "CTestTestfile.cmake").touch()
                collector.write_json(inventory, {"tests": rows})
                calls = []

                def run(command, stdout, stderr, *, timeout, env=None):
                    calls.append((command, timeout, env))
                    self.assertEqual(Path(command[command.index("--test-dir") + 1]),
                                     semantic.resolve())
                    if "--show-only=json-v1" in command:
                        expr = command[command.index("--tests-regex") + 1]
                        eligible = rows[:1] if mismatch else rows
                        stdout.write(json.dumps({"tests": [row for row in eligible
                                                           if re.fullmatch(expr, row["name"])]}).encode())
                        return {"timed_out": False, "returncode": 0}
                    function = env["NEVERD_CI_FAILURE_SNAPSHOT_FUNCTION"]
                    name = next(row["name"] for row in rows if row["name"].endswith("/" + function))
                    junit_file = Path(command[command.index("--output-junit") + 1])
                    log_file = Path(command[command.index("--output-log") + 1])
                    self.assertEqual(junit_file.parent, Path(env["NEVERD_CI_FAILURE_SNAPSHOT_DIR"]))
                    self.assertEqual(command[command.index("--tests-regex") + 1],
                                     "^" + re.escape(name) + "$")
                    ET.ElementTree(junit(name, status="run", child=None)).write(junit_file)
                    log_file.write_text(f"1: [ RUN      ] {name}\n1: [       OK ] {name} (1 ms)\n")
                    return {"timed_out": False, "returncode": 0}

                argv = ["collector", "--build-dir", str(root), "--inventory", str(inventory),
                        "--output-dir", str(output)]
                with mock.patch.object(collector, "run_bounded", side_effect=run), \
                        mock.patch.object(collector.sys, "argv", argv), \
                        mock.patch.dict(collector.os.environ, {"RUNNER_OS": "Linux"}), \
                        mock.patch.object(collector, "check_capture", return_value=([], [])):
                    self.assertEqual(collector.main(), int(mismatch))
                summary = collector.read_json(output / "summary.json")
                self.assertEqual(summary["semantic_all_passed"], not mismatch)
                self.assertEqual(len(summary["cases"]), 2)
                self.assertEqual([timeout for _, timeout, _ in calls],
                                 [600, 600, 720, 600] if mismatch else [600, 720, 720])
                self.assertEqual([r["semantic_outcome"] for r in summary["cases"]],
                                 ["passed", "unavailable"] if mismatch else ["passed", "passed"])
                receipt = collector.read_json(output / OWNER / "discovery-receipt.json")
                self.assertEqual("error" in receipt, mismatch)


if __name__ == "__main__":
    unittest.main()
