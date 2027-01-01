import ast
import itertools
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest
from fnmatch import fnmatchcase
from pathlib import Path, PurePosixPath, PureWindowsPath


ROOT = Path(__file__).resolve().parents[2]
CMAKE_HELPERS = ROOT / "cmake" / "AddNeverD.cmake"
CLANG_FORMAT_CONFIG = ROOT / ".clang-format"
EXAMPLE_PLUGIN_CMAKE = ROOT / "plugins" / "example" / "CMakeLists.txt"
EXAMPLE_PLUGIN_SOURCE = ROOT / "plugins" / "example" / "example_plugin.c"
SEMANTIC_CMAKE = ROOT / "unittests" / "semantic" / "CMakeLists.txt"
SEMANTIC_PLUGIN_CMAKE = ROOT / "plugins" / "example" / "semantic" / "CMakeLists.txt"
WORKFLOW = ROOT / ".github" / "workflows" / "ci.yml"
STYLE_WORKFLOW = ROOT / ".github" / "workflows" / "llvm-style.yml"
STYLE_EXPECTATIONS = ROOT / "scripts" / "tests" / "CIStyleExpectations.def"
# These configure-only fixtures inspect target metadata without building runtimes.
CONFIGURE_ONLY_OPTIONS = tuple(
    f"-DNEVERD_ENABLE_{provider}=OFF"
    for provider in ("MIMALLOC", "TBB", "HIGHWAY", "SIMDUTF", "SIMDJSON")
)


class CiConfigurationTests(unittest.TestCase):
    def assert_manually_dispatched(self, source, *, callable=False):
        triggers = source.split("\non:\n", 1)[1].split("\npermissions:", 1)[0]
        self.assertEqual(re.findall(r"(?m)^  ([a-z_]+):", triggers),
                         ["workflow_dispatch", "workflow_call"] if callable
                         else ["workflow_dispatch"])

    def test_web_release_gate_honors_cancellation_and_requires_complete_results(self):
        shell = "/bin/bash" if Path("/bin/bash").is_file() else shutil.which("bash")
        if shell is None:
            self.skipTest("bash is unavailable")
        source = WORKFLOW.with_name("web-release-qualification.yml").read_text()
        gate = source.split("\n  release-gate:\n", 1)[1]
        self.assertIn("needs: [inputs, producers, resources]", gate)
        self.assertIn("if: ${{ !cancelled() }}", gate)
        step = self.workflow_step_containing(source, "Require both complete qualifications")
        script = textwrap.dedent(step.split("        run: |\n", 1)[1])
        keys = ("INPUT_RESULT", "PRODUCER_RESULT", "RESOURCE_RESULT")
        for results in itertools.product(("success", "failure", "cancelled", "skipped"),
                                         repeat=3):
            with self.subTest(results=results):
                result = subprocess.run(
                    [shell, "--noprofile", "--norc", "-c", script],
                    env={**os.environ, **dict(zip(keys, results))},
                    capture_output=True, text=True, timeout=30)
                self.assertEqual(result.returncode == 0,
                                 results == ("success",) * 3,
                                 result.stdout + result.stderr)

    def test_acceleration_matrix_runs_with_native_bash_and_default_options(self):
        shell = "/bin/bash" if Path("/bin/bash").is_file() else shutil.which("bash")
        if shell is None:
            self.skipTest("bash is unavailable")
        source = WORKFLOW.with_name("performance-libraries.yml").read_text()
        step = self.workflow_step_containing(
            source, "Test enabled and disabled libraries, including installed binaries")
        script = textwrap.dedent(step.split("        run: |\n", 1)[1])
        # Run the real loop and argument expansion, including macOS Bash 3.2.
        # Only external build/test commands are replaced by argument capture.
        commands = r'''
cmake() { printf '%s\0' "$@"; printf '\n'; }
python() { return 0; }
find() { return 0; }
'''
        for runner in ("macOS", "Linux", "Windows"):
            with self.subTest(runner=runner):
                result = subprocess.run(
                    [shell, "--noprofile", "--norc", "-c", commands + script],
                    env={**os.environ, "RUNNER_OS": runner},
                    capture_output=True, text=True, timeout=30)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                calls = [line.rstrip("\0").split("\0")
                         for line in result.stdout.splitlines()]
                self.assertEqual(len(calls), 8)
                for index, (mode, profile) in enumerate(
                        (m, p) for m in ("ON", "OFF") for p in ("Release", "Debug")):
                    args = calls[2 * index]
                    build = f"build-accel-{mode}-{profile}"
                    self.assertEqual(args[args.index("-B") + 1], build)
                    self.assertIn(f"-DCMAKE_BUILD_TYPE={profile}", args)
                    self.assertIn(f"-DNEVERD_TEST_EXPECT_ACCELERATION={mode}", args)
                    for provider in ("TBB", "HIGHWAY", "SIMDUTF", "SIMDJSON"):
                        options = [arg for arg in args
                                   if arg.startswith(f"-DNEVERD_ENABLE_{provider}=")]
                        self.assertEqual(options, [] if mode == "ON" else
                                         [f"-DNEVERD_ENABLE_{provider}=OFF"])
                    self.assertEqual(calls[2 * index + 1],
                                     ["--install", build, "--prefix", f"{build}/installed"])

    def test_native_scheduler_selects_test_audits_on_windows_and_unix(self):
        native = WORKFLOW.with_name("native-pipeline.yml").read_text()
        step = self.workflow_step_containing(
            native, "Repeat native contracts with native threads")
        selection = re.search(
            r"Path\('build-abi/evidence'\)\.glob\('([^']+)'\)", step)
        self.assertIsNotNone(selection)
        audits = {"NeverDAccelerationTests.json", "NeverDX86NativeStateAuditTests.json"}
        receipts = {"neverd-build-receipt.json", "neverd-dependency-inputs.json",
                    "neverd-fork-snapshot.json"}
        # Windows Path.glob is case-insensitive: dependency receipts also match
        # the old NeverD*.json pattern, but do not contain test inventories.
        for path_type in (PurePosixPath, PureWindowsPath):
            with self.subTest(path_type=path_type):
                selected = {name for name in audits | receipts
                            if path_type(name).match(selection.group(1))}
                self.assertEqual(selected, audits)

    def test_dispatched_capstone_checks_keep_native_and_product_contracts(self):
        native = WORKFLOW.with_name("native-pipeline.yml").read_text()
        product = WORKFLOW.with_name("web-windows-qualification.yml").read_text()
        self.assert_manually_dispatched(native)
        self.assert_manually_dispatched(product, callable=True)

        owners = {"NeverDX86NativeStateAuditTests", "NeverDX86LegacyAlignedMoveTests",
                  "NeverDX86UndefinedEffectsTests"}
        for name in ("Build production and complete focused test owners",
                     "Repeat native contracts with native threads"):
            step = self.workflow_step_containing(native, name)
            command = step.split("--target", 1)[1].split("\n          python", 1)[0]
            self.assertTrue(owners <= set(re.findall(r"\bNeverD\w+Tests\b", command)))
        audit = self.workflow_step_containing(native, "Require every focused C++ case")
        for owner in owners:
            self.assertIn("('" + owner + "',", audit)

    def test_dispatched_capstone_fork_suite_keeps_every_compiler(self):
        native = WORKFLOW.with_name("native-pipeline.yml").read_text(encoding="utf-8")
        contract = WORKFLOW.with_name("capstone-contract.yml").read_text(encoding="utf-8")
        self.assertNotIn("build-capstone-core", native)
        self.assertIn("build-capstone-core", contract)
        self.assert_manually_dispatched(contract)
        for source in (native, contract):
            matrix = source.split("        include:\n", 1)[1].split("\n    env:", 1)[0]
            matrix = matrix.split("\n    defaults:", 1)[0]
            self.assertEqual(re.findall(r"- name: (.*)", matrix), [
                "Linux x64", "macOS arm64", "Windows x64 MSVC", "Windows x64 clang-cl",
            ])

    def test_native_pipeline_requires_manual_dispatch(self):
        native = WORKFLOW.with_name("native-pipeline.yml").read_text(encoding="utf-8")
        self.assert_manually_dispatched(native)
        step = self.workflow_step_containing(
            native, "Verify actual SDK allocation and native worker requests")
        for test in ("NeverDWorkerCallSiteTypes", "NeverDWorkerNativeMapping"):
            self.assertIn(test, step)

    def test_msvc_test_targets_select_extended_coff_objects(self):
        for msvc_style in (False, True):
            with self.subTest(msvc_style=msvc_style), tempfile.TemporaryDirectory(
                    prefix="neverd-test-object-format-") as directory:
                root = Path(directory)
                (root / "probe.cpp").write_text("int main() { return 0; }\n")
                # Exercise the real test helper and generated compile command.
                # The MSVC branch is configuration-only on non-Windows hosts;
                # the native CI compiler is still required to certify it.
                source = textwrap.dedent(f"""\
                    cmake_minimum_required(VERSION 3.20)
                    project(TestObjectFormat LANGUAGES CXX)
                    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
                    add_library(GTest::gtest INTERFACE IMPORTED)
                    add_library(GTest::gtest_main INTERFACE IMPORTED)
                    include("{CMAKE_HELPERS.as_posix()}")
                    set(MSVC {"TRUE" if msvc_style else "FALSE"})
                    add_neverd_unittest(OwnedFixture probe.cpp)
                    """)
                (root / "CMakeLists.txt").write_text(source)
                build = root / "build"
                result = subprocess.run(
                    ["cmake", "-S", str(root), "-B", str(build), "-G", "Ninja",
                     *CONFIGURE_ONLY_OPTIONS],
                    capture_output=True, text=True, check=False,
                )
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                commands = json.loads((build / "compile_commands.json").read_text())
                # Inspect this test target's generated compile command.
                commands = [entry for entry in commands
                            if Path(entry["file"]).name == "probe.cpp"]
                self.assertEqual(len(commands), 1)
                command = commands[0]
                tokens = command.get("arguments") or re.findall(
                    r'"[^\"]*"|\S+', command["command"])
                flags = {token.strip('"').casefold() for token in tokens}
                self.assertEqual("/bigobj" in flags, msvc_style)

    def _check_process_scheduling(self, execution, owner, cases, default_timeout):
        # CTest evaluates TEST_INCLUDE_FILES without the project's
        # cmake_minimum_required policy scope. No guest runs here.
        with tempfile.TemporaryDirectory(prefix="neverd-ctest-process-") as directory:
            root = Path(directory)
            source = ""
            for name in cases:
                source += f'add_test("{name}" "{Path(sys.executable).as_posix()}")\n'
                source += f'set_tests_properties("{name}" PROPERTIES TIMEOUT {default_timeout})\n'
            source += f"set({owner}_TESTS "
            source += " ".join(f'"{name}"' for name in cases) + ")\n"
            source += f'include("{execution.as_posix()}")\n'
            (root / "CTestTestfile.cmake").write_text(source, encoding="utf-8")
            result = subprocess.run(
                ["ctest", "--test-dir", str(root), "--show-only=json-v1"],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertNotIn("CMP0057", result.stderr)
            tests = json.loads(result.stdout)["tests"]
            self.assertEqual({test["name"] for test in tests}, set(cases))
            for test in tests:
                props = {p["name"]: p["value"] for p in test["properties"]}
                self.assertEqual((props["TIMEOUT"], props.get("RUN_SERIAL", False)),
                                 cases[test["name"]], test["name"])

    def test_windows_serial_policy_runs_in_ctest_without_project_policies(self):
        execution = ROOT / "unittests" / "emulation" / "WindowsTestExecution.cmake"
        inventory = execution.with_suffix(".def").read_text(encoding="utf-8")
        rule = re.search(
            r'NEVERD_WINDOWS_TEST_SERIAL\(\s*"([^"]+)",\s*"([^"]+)",'
            r'\s*"([^"]+)",\s*"([^"]+)"\s*\)', inventory,
        )
        self.assertIsNotNone(rule)
        instantiation, suite, case, backend = rule.groups()
        selected = f"{instantiation}/{suite}.{case}/{backend}"
        neighbor = f"{instantiation}/{suite}.{case}/OtherBackend"
        annotated = selected + f"  # GetParam() = {backend}"
        other_annotated = neighbor + "  # GetParam() = OtherBackend"
        for names, serial in (
                ((selected, neighbor), {selected}),
                ((annotated, other_annotated), {annotated}),
                ((selected + "Extra", neighbor), set()),
                ((neighbor,), set()), ((), set())):
            with self.subTest(names=names):
                cases = {name: (17, name in serial) for name in names}
                self._check_process_scheduling(execution, "NeverDWindowsProcessTests", cases, 17)

    def test_android_batch_timeouts_preserve_neighbor_cases(self):
        execution = ROOT / "unittests" / "emulation" / "AndroidTestExecution.cmake"
        prefix = "OptimizationPackingAndBackend/AndroidSemaphore."
        wake = "MultipleWaitersRecheckTokensAfterEveryWake"
        pending = "PendingWaitsKeepFailureAndDeadlockVisible"
        cases = {
            prefix + wake + "/semaphore_O0_none_hvf": (390, False),
            prefix + wake + "/semaphore_O2_relr_unicorn": (390, False),
            prefix + pending + "/semaphore_O0_android_hvf  # GetParam() = 5": (150, False),
            prefix + pending + "/semaphore_O2_none_unicorn": (150, False),
            prefix + wake + "Extra/0": (30, False),
            "Compiled/AndroidSemaphore." + pending + "/0": (30, False),
            prefix + "DisabledWaitAndUnsupportedTimedWaitDoNotSucceed/0": (30, False),
            "Compiled/AndroidDevices.SustainedGPUCommandsPreserveTimeAndContextOwnership/1": (150, False),
            "Compiled/AndroidDevices.GPUObjectsShareMemoryAndRetireOnlyTheirFinalOwner/1": (300, True),
        }
        self._check_process_scheduling(execution, "NeverDAndroidNativeTests", cases, 30)

    def test_android_jni_batches_budget_each_call_form(self):
        execution = ROOT / "unittests" / "emulation" / "AndroidTestExecution.cmake"
        prefix = "Backends/AndroidJNI."
        modes = {
            "BinderTransportUsesGuestServiceAndRetainedReplyArenas": 15,
            "BinderObjectsRetainProxyIdentityAndDriverOwnership": 6,
            "JavaBinderDispatchUsesPoolAndIncomingNativeContinuations": 7,
            "ParcelBorrowedRepliesGrowWithSharedBinderOwnership": 18,
            "EventLogOverloadsAndTruncationShareOneWriteTranscript": 4,
        }
        cases = {prefix + "VMThreadAttachmentAndVersions/1": (30, False)}
        for method, count in modes.items():
            budget = count * 3 * 30 + 30
            cases[prefix + method + "/1"] = (budget, False)
            cases[prefix + method + "/17  # GetParam() = 17"] = (budget, False)
            cases[prefix + method + "Extra/1"] = (30, False)
            cases["Compiled/AndroidJNI." + method + "/1"] = (30, False)
        self._check_process_scheduling(execution, "NeverDAndroidNativeTests", cases, 30)

    def test_linux_sustained_gpu_isolates_only_whp_x64(self):
        execution = ROOT / "unittests" / "emulation" / "LinuxProcessTestExecution.cmake"
        prefix = "Backends/LinuxProcess.SustainedGPUCommandsPreserveTimeAndContextOwnership/"
        cases = {
            prefix + "WhpX64": (75, True),
            prefix + "WhpX64  # GetParam() = WhpX64": (75, True),
            prefix + "WhpX64Extra": (75, False),
            prefix + "KvmX64  # GetParam() = KvmX64": (75, False),
            prefix + "4-byte object <00-00 00-00>": (75, False),
            prefix + "Other  # GetParam() = /WhpX64": (75, False),
            prefix + "UnicornX64": (75, False),
            "Backends/LinuxProcess.GPUObjectStorageChecksCompletePagesAndLifetime/WhpX64": (20, False),
        }
        self._check_process_scheduling(execution, "NeverDLinuxProcessTests", cases, 20)

    def test_driver_batch_timeouts_preserve_exact_method_and_backend_boundaries(self):
        execution = ROOT / "unittests" / "emulation" / "DriverBatchTestExecution.cmake"
        methods = (
            "Backends/KernelFileObjectExecution.OriginalBufferedNativeFileTransfers",
            "Backends/KernelIntegerFormattingExecution.OriginalImportsAndLookupPreserveAllValueBits",
        )
        wdk = "Backends/KernelIntegerFormattingExecution.GenuineWdkCallsPreserveAllValueBits"
        variants = ("LegacyPreferred", "LegacyRebased", "CheckedPreferred", "CheckedRebased")
        selected = {f"{method}/whp{variant}" for method in methods for variant in variants}
        genuine = {f"{wdk}/kvm{variant}" for variant in variants}
        neighbors = {
            f"{method}/{backend}{variant}"
            for method in (*methods, wdk)
            for backend in ("unicorn", "kvm", "hvf", "whp")
            for variant in variants
        } - selected - genuine
        neighbors |= {name + "Extra" for name in selected | genuine} | {
            "Other/KernelFileObjectExecution.OriginalBufferedNativeFileTransfers/whpLegacyPreferred",
            "Backends/KernelFileObjectExecution.OriginalDriverQueriesBufferedFileInformation/whpLegacyPreferred",
        }
        for annotated in (False, True):
            with self.subTest(annotated=annotated), tempfile.TemporaryDirectory(
                    prefix="neverd-driver-batch-policy-") as directory:
                root = Path(directory)
                original = sorted(selected | genuine | neighbors)
                names = [name + ("  # GetParam() = bytes" if annotated else "")
                         for name in original]
                source = ""
                for name in names:
                    source += f'add_test("{name}" "{Path(sys.executable).as_posix()}")\n'
                    source += f'set_tests_properties("{name}" PROPERTIES TIMEOUT 30)\n'
                source += "set(NeverDNativeDriverTests_TESTS "
                source += " ".join(f'"{name}"' for name in names) + ")\n"
                source += f'include("{execution.as_posix()}")\n'
                (root / "CTestTestfile.cmake").write_text(source, encoding="utf-8")
                result = subprocess.run(
                    ["ctest", "--test-dir", str(root), "--show-only=json-v1"],
                    capture_output=True, text=True, timeout=30,
                )
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertNotIn("CMP0057", result.stderr)
                tests = json.loads(result.stdout)["tests"]
                self.assertEqual({test["name"] for test in tests}, set(names))
                for test in tests:
                    name = test["name"].split("  # GetParam() = ", 1)[0]
                    props = {p["name"]: p["value"] for p in test["properties"]}
                    if name in genuine:
                        # Two WDK builds, two schedulers and two entry modes.
                        self.assertEqual(props["TIMEOUT"], 2 * 2 * 2 * 30 + 30)
                    elif name in selected:
                        guest_allowance = 18 * 5 if "FileObject" in name else 4 * 30
                        self.assertGreater(props["TIMEOUT"], guest_allowance)
                        self.assertLessEqual(props["TIMEOUT"], 180)
                    else:
                        self.assertEqual(props["TIMEOUT"], 30)
                    self.assertFalse(props.get("RUN_SERIAL", False))

    def test_darwin_batch_timeouts_cover_guests_without_changing_neighbor_cases(self):
        execution = ROOT / "unittests" / "emulation" / "DarwinTestExecution.cmake"
        guest_counts = {
            "CreatedDirectoryFileSystemsKeepActualParentAndHeldLifetime": 8,
            "CreatedRegularAttributesKeepIndependentProvidersAndObjectState": 20,
            "AttributeNamesPreserveReferencesAndRetainedIdentity": 3,
        }
        profiles = ("MacOSARM64_hvf", "IOSARM64_hvf", "SimulatorARM64_hvf",
                    "MacOSARM64_unicorn", "MacOSX64_whp", "MacOSX64_kvm")
        selected = {
            f"Transports/DarwinProcess.{method}/{profile}": guests * 20
            for method, guests in guest_counts.items() for profile in profiles
        }
        neighbors = {name.replace("/MacOSARM64_hvf", "Extra/MacOSARM64_hvf")
                     for name in selected if name.endswith("/MacOSARM64_hvf")} | {
            "Other/DarwinProcess.CreatedDirectoryFileSystemsKeepActualParentAndHeldLifetime/MacOSARM64_hvf",
            "Transports/DarwinProcess.CreatedRegularSynchronizationKeepsIndependentProvidersAndState/MacOSARM64_hvf",
        }
        previous = {
            "Transports/DarwinProcess.ImmediateSelectPreservesBitmapsCopiesAndProviderPremises/MacOSARM64_hvf": 120,
            "Transports/DarwinProcess.SymbolicFileSystemsKeepOwnSnapshotAndFollowedTargetSeparate/MacOSARM64_hvf": 240,
        }
        with tempfile.TemporaryDirectory(prefix="neverd-darwin-batch-policy-") as directory:
            root = Path(directory)
            names = sorted(set(selected) | neighbors | set(previous))
            source = ""
            for name in names:
                source += f'add_test("{name}" "{Path(sys.executable).as_posix()}")\n'
                source += f'set_tests_properties("{name}" PROPERTIES TIMEOUT 30)\n'
            source += "set(NeverDDarwinProcessTests_TESTS "
            source += " ".join(f'"{name}"' for name in names) + ")\n"
            source += f'include("{execution.as_posix()}")\n'
            (root / "CTestTestfile.cmake").write_text(source, encoding="utf-8")
            result = subprocess.run(
                ["ctest", "--test-dir", str(root), "--show-only=json-v1"],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            tests = json.loads(result.stdout)["tests"]
            self.assertEqual({test["name"] for test in tests}, set(names))
            for test in tests:
                name = test["name"]
                props = {p["name"]: p["value"] for p in test["properties"]}
                if name in selected:
                    self.assertGreater(props["TIMEOUT"], selected[name])
                    self.assertLessEqual(props["TIMEOUT"], selected[name] + 30)
                    self.assertEqual(props["TIMEOUT"] % 30, 0)
                else:
                    self.assertEqual(props["TIMEOUT"], previous.get(name, 30))
                self.assertFalse(props.get("RUN_SERIAL", False))

    def assert_link_configuration(self, root: Path):
        result = subprocess.run(
            ["cmake", "-S", str(root), "-B", str(root / "build"),
             *CONFIGURE_ONLY_OPTIONS],
            capture_output=True,
            text=True,
            timeout=120,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_med_ir_exports_source_abi_and_objc_dependencies(self):
        with tempfile.TemporaryDirectory(prefix="neverd-med-ir-link-") as directory:
            root = Path(directory)
            (root / "CMakeLists.txt").write_text(
                'cmake_minimum_required(VERSION 3.20)\n'
                'project(MedIRDependencies LANGUAGES CXX)\n'
                'foreach(component capstone_static NeverDIR NeverDLoader)\n'
                '  add_library(${component} INTERFACE)\n'
                'endforeach()\n'
                f'include("{CMAKE_HELPERS.as_posix()}")\n'
                f'add_subdirectory("{(ROOT / "lib/ir/med").as_posix()}" med)\n'
                'get_target_property(dependencies NeverDIRMed INTERFACE_LINK_LIBRARIES)\n'
                'foreach(required NeverDIR NeverDLoader)\n'
                '  if(NOT required IN_LIST dependencies)\n'
                '    message(SEND_ERROR "IRMed must export ${required}")\n'
                '  endif()\n'
                'endforeach()\n',
                encoding="utf-8",
            )
            self.assert_link_configuration(root)

    def test_loader_exports_its_source_abi_component_dependency(self):
        with tempfile.TemporaryDirectory(prefix="neverd-loader-link-") as directory:
            root = Path(directory)
            (root / "CMakeLists.txt").write_text(
                'cmake_minimum_required(VERSION 3.20)\n'
                'project(LoaderDependency LANGUAGES CXX)\n'
                'foreach(component capstone_static NeverDIR NeverDEVM NeverDSBF)\n'
                '  add_library(${component} INTERFACE)\n'
                'endforeach()\n'
                f'include("{CMAKE_HELPERS.as_posix()}")\n'
                f'add_subdirectory("{(ROOT / "lib/loader").as_posix()}" loader)\n'
                'get_target_property(dependencies NeverDLoader INTERFACE_LINK_LIBRARIES)\n'
                'if(NOT "NeverDIR" IN_LIST dependencies)\n'
                '  message(FATAL_ERROR "Loader must export its SourceABI dependency")\n'
                'endif()\n',
                encoding="utf-8",
            )
            self.assert_link_configuration(root)

    def workflow_job(self, source: str, name: str) -> str:
        marker = f"\n  {name}:\n"
        self.assertEqual(source.count(marker), 1, name)
        body = source.split(marker, 1)[1]
        return re.split(r"(?m)^  [\w-]+:", body, maxsplit=1)[0]

    def workflow_step_containing(self, source: str, needle: str) -> str:
        command_index = source.index(needle)
        step_start = source.rfind("      - name:", 0, command_index)
        self.assertNotEqual(step_start, -1, f"no workflow step owns {needle!r}")
        step_end = source.find("\n      - name:", command_index)
        if step_end == -1:
            step_end = len(source)
        return source[step_start:step_end]

    def test_low_ir_exports_decoder_and_libc_dependencies(self):
        with tempfile.TemporaryDirectory(prefix="neverd-low-ir-link-") as directory:
            root = Path(directory)
            (root / "CMakeLists.txt").write_text(
                'cmake_minimum_required(VERSION 3.20)\n'
                'project(LowIRDependencies LANGUAGES C CXX)\n'
                'foreach(component capstone_static NeverDDecode NeverDLibC '
                'NeverDSolver NeverDSymbolic)\n'
                '  add_library(${component} INTERFACE)\n'
                'endforeach()\n'
                f'include("{CMAKE_HELPERS.as_posix()}")\n'
                f'add_subdirectory("{(ROOT / "lib/ir/low").as_posix()}" low)\n'
                'get_target_property(dependencies NeverDIRLow INTERFACE_LINK_LIBRARIES)\n'
                'foreach(required NeverDDecode NeverDLibC)\n'
                '  if(NOT required IN_LIST dependencies)\n'
                '    message(SEND_ERROR "IRLow must export ${required}")\n'
                '  endif()\n'
                'endforeach()\n',
                encoding="utf-8",
            )
            self.assert_link_configuration(root)

    def test_llvm_style_workflow_pins_formatter_and_checks_event_diff(self):
        source = STYLE_WORKFLOW.read_text(encoding="utf-8")
        self.assert_manually_dispatched(source)

        declarations = STYLE_EXPECTATIONS.read_text(encoding="utf-8")
        pattern = r'NEVERD_CI_STYLE_EXPECTATION\(\s*((?:"(?:[^"\\]|\\.)*"\s*)+)\)'
        expectations = tuple(
            ast.literal_eval("(" + literal + ")")
            for literal in re.findall(pattern, declarations, re.DOTALL)
        )
        self.assertTrue(expectations)
        self.assertEqual(
            len(expectations), declarations.count("NEVERD_CI_STYLE_EXPECTATION(")
        )
        for expected in expectations:
            with self.subTest(expected=expected):
                self.assertIn(expected, source)

        self.assertNotIn("submodules:", source)
        self.assertNotIn("cmake --build", source)
        checkout_step = self.workflow_step_containing(source, "actions/checkout@")
        self.assertIn("persist-credentials: false", checkout_step)

    def test_clang_format_configuration_is_based_on_llvm_style(self):
        source = CLANG_FORMAT_CONFIG.read_text(encoding="utf-8")

        self.assertEqual(source.count("BasedOnStyle: LLVM\n"), 1)
        self.assertNotIn("DisableFormat: true", source)

    def test_google_test_discovery_is_serial_configurable_and_bounded(self):
        source = CMAKE_HELPERS.read_text(encoding="utf-8")
        self.assertIn('"TIMEOUT;DISCOVERY_TIMEOUT"', source)
        self.assertIn(
            'if(NOT DEFINED ARG_DISCOVERY_TIMEOUT OR ARG_DISCOVERY_TIMEOUT STREQUAL "")',
            source,
        )
        self.assertIn("set(ARG_DISCOVERY_TIMEOUT 120)", source)
        self.assertIn("DISCOVERY_MODE PRE_TEST", source)
        self.assertIn("DISCOVERY_TIMEOUT ${ARG_DISCOVERY_TIMEOUT}", source)
        self.assertNotIn("DISCOVERY_MODE POST_BUILD", source)
        self.assertNotIn("DISCOVERY_TIMEOUT -1", source)

    def test_inventory_heavy_test_suites_extend_discovery_timeout(self):
        source = SEMANTIC_CMAKE.read_text(encoding="utf-8")

        self.assertEqual(source.count("  DISCOVERY_TIMEOUT 600\n"), 2)
        for target in ("NeverDSemanticTests", "NeverDPatchFullTests"):
            marker = f"add_neverd_unittest({target}\n"
            with self.subTest(target=target):
                self.assertEqual(source.count(marker), 1)
                invocation = source.split(marker, 1)[1].split("\n)", 1)[0]
                self.assertIn("  DISCOVERY_TIMEOUT 600\n", f"{invocation}\n")

        patch_invocation = source.split(
            "add_neverd_unittest(NeverDPatchFullTests\n", 1
        )[1].split("\n)", 1)[0]
        self.assertIn("  TIMEOUT 1800\n", f"{patch_invocation}\n")

    def test_computed_goto_structure_gate_is_small_and_never_profile_excluded(self):
        semantic = SEMANTIC_CMAKE.read_text(encoding="utf-8")
        workflow = WORKFLOW.read_text(encoding="utf-8")

        marker = "add_neverd_unittest(NeverDComputedGotoTests\n"
        self.assertEqual(semantic.count(marker), 1)
        invocation = semantic.split(marker, 1)[1].split("\n)", 1)[0]
        self.assertEqual(
            invocation.count(
                "  allplatform/controlflow/AllPlatform_ComputedGotoRTTests.cpp\n"
            ),
            1,
        )
        self.assertIn("NEVERD_COMPUTED_GOTO_STRUCTURAL_ONLY=1", semantic)
        self.assertNotIn(
            "ComputedGoto",
            "\n".join(
                line for line in workflow.splitlines() if "exclude_labels:" in line
            ),
        )

    def test_workflow_executes_this_configuration_contract(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        step_marker = "      - name: Run repository and script checks\n"
        self.assertEqual(source.count(step_marker), 1)
        verify_step = source.split(step_marker, 1)[1].split("\n  build-and-test:", 1)[0]
        self.assertEqual(verify_step.count("scripts.tests.test_ci_configuration"), 1)
        self.assertEqual(
            verify_step.count("scripts.tests.test_audit_ci_test_inventory"), 1
        )
        self.assertEqual(
            verify_step.count("scripts.tests.test_audit_ci_test_results"), 1
        )
        self.assertEqual(verify_step.count("scripts.tests.test_ci_test_reuse"), 1)
        self.assertEqual(
            verify_step.count("scripts.tests.test_neverd_bench_harness"), 1
        )

    def test_host_independent_checks_run_once_and_gate_the_native_matrix(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        checks = source.split("  repository-checks:\n", 1)[1].split(
            "\n  source-provenance:\n", 1
        )[0]
        self.assertIn("    runs-on: ubuntu-24.04\n", checks)
        # Nothing here reads a submodule or commit history.
        self.assertNotIn("submodules:", checks)
        self.assertNotIn("fetch-depth:", checks)

        build = source.split("\n  build-and-test:\n", 1)[1].split("\n  native-cpu:\n", 1)[0]
        self.assertIn("    needs: repository-checks\n", build)
        self.assertEqual(
            re.search(r"(?m)^    if: (.*)$", checks).group(1),
            re.search(r"(?m)^    if: (.*)$", build).group(1),
        )
        # Linux gets these from the gate; the other hosts repeat only their own.
        host_step = self.workflow_step_containing(build, "Verify host-specific script behavior")
        self.assertIn("if: runner.os != 'Linux'", host_step)
        for module in ("test_ci_configuration", "test_audit_ci_test_inventory",
                       "test_audit_ci_test_results", "test_ci_test_reuse",
                       "test_prepare_source_dialect_corpus", "test_check_capabilities"):
            with self.subTest(module=module):
                self.assertRegex(checks, rf"scripts\.tests\.{module}\b")
                self.assertRegex(host_step, rf"scripts\.tests\.{module}\b")
        # MSVC composes its own flags; macOS uses the Clang flags Linux checks.
        flags_step = self.workflow_step_containing(build, "Verify Debug and Release target flags")
        self.assertIn("if: runner.os != 'macOS'", flags_step)
        self.assertIn("scripts.tests.test_debug_build_configuration", flags_step)

    def test_source_provenance_reports_without_holding_back_the_native_matrix(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        job = source.split("\n  source-provenance:\n", 1)[1].split(
            "\n  build-and-test:\n", 1
        )[0]
        build = source.split("\n  build-and-test:\n", 1)[1].split("\n  native-cpu:\n", 1)[0]
        # The audit runs once and reads the newest 16 commits.
        self.assertEqual(source.count("scripts/check_source_provenance.py --"), 1)
        self.assertIn("scripts/check_source_provenance.py --history-commits 16", job)
        self.assertIn("fetch-depth: 32", job)
        self.assertNotIn("\n    needs:", job)
        self.assertNotIn("source-provenance", build)
        self.assertEqual(
            re.search(r"(?m)^    if: (.*)$", job).group(1),
            re.search(r"(?m)^    if: (.*)$", build).group(1),
        )

    def test_cases_that_execute_only_on_macos_stay_on_the_macos_leg(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        step = self.workflow_step_containing(source, "Verify host-specific script behavior")
        macos = step.split('if [[ "$RUNNER_OS" == "macOS" ]]; then', 1)[1].split("fi\n", 1)[0]
        for module, case in (
            ("test_audit_evm_opcode_metadata",
             "EVMOpcodeAuditTests.test_darwin_sandbox_denies_host_sentinel_outside_capability_roots"),
            ("test_generate_objc_receiver_declarations",
             "ObjCReceiverDeclarationTests.test_compiler_distinguishes_interfaces_forwards_and_category_owners"),
        ):
            with self.subTest(case=case):
                self.assertIn(f"scripts.tests.{module}.{case}\n", macos)
                self.assertIn("def " + case.split(".", 1)[1] + "(",
                              (ROOT / "scripts" / "tests" / f"{module}.py").read_text(encoding="utf-8"))

    def test_known_failure_snapshots_run_only_when_dispatched(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        for name in ("Capture the existing first-fatal semantic failures",
                     "Upload first-fatal semantic evidence"):
            with self.subTest(name=name):
                step = source.split(f"      - name: {name}\n", 1)[1].split("\n      - name:", 1)[0]
                self.assertIn("github.event_name == 'workflow_dispatch'", step)

    def test_dev_pushes_finish_instead_of_cancelling_each_other(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        concurrency = source.split("\nconcurrency:\n", 1)[1].split("\n\n", 1)[0]
        self.assertIn("cancel-in-progress: ${{ github.ref != 'refs/heads/dev' }}", concurrency)

    def test_dispatched_engine_and_gui_keep_separate_owners(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        self.assert_manually_dispatched(source)
        # Ignoring the GUI is only correct while this build leaves it out.
        self.assertNotIn("NEVERD_BUILD_GUI=ON", source)
        # The GUI workflow owns the GUI's Python test and its checks.
        gui = WORKFLOW.with_name("gui.yml").read_text(encoding="utf-8")
        self.assert_manually_dispatched(gui)
        self.assertIn("-s tools/neverd-gui/benchmarks/tests -p test_startup_bench.py", gui)
        self.assertNotIn("test_startup_bench", WORKFLOW.read_text(encoding="utf-8"))

    def test_fixture_workbench_uses_llvm_from_the_pinned_source(self):
        gui = WORKFLOW.with_name("gui.yml").read_text(encoding="utf-8")
        # The fixture supplies the engine's C ABI, not the updater's LLVM libraries.
        step = self.workflow_step_containing(gui, "Build workbench with fixture SDK")
        checkout = gui.split("\n  desktop:\n", 1)[1].split(step, 1)[0]
        self.assertRegex(checkout, r"git submodule update --init [^\n]*third_party/llvm-project\b")
        bootstrap, configure = step.split("cmake -S tools/neverd-gui -B build-gui ", 1)
        self.assertIn("cmake -S third_party/llvm-project/llvm -B build-gui-llvm ", bootstrap)
        self.assertRegex(bootstrap, r"scripts/build\.py build-gui-llvm .*--target LLVMSupport LLVMTargetParser\b")
        self.assertIn('-DLLVM_DIR="$GITHUB_WORKSPACE/build-gui-llvm/lib/cmake/llvm"', configure)
        self.assertIn("-DNEVERD_ENGINE_LIBRARY=", configure)

    def test_desktop_retains_dialog_failures_without_console_output(self):
        gui = WORKFLOW.with_name("gui.yml").read_text(encoding="utf-8")
        cmake = (ROOT / "tools/neverd-gui/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn('"${_neverd_gui_ci_log_dir}/update.txt,txt"', cmake)
        self.assertIn('neverd-gui-update-tests ${_neverd_update_test_log_args}', cmake)
        self.assertIn('"update.txt": "ci-diagnostics/update.txt"', gui)
        self.assertIn('"${_neverd_gui_ci_log_dir}/signature-download.txt,txt"', cmake)
        self.assertIn("neverd-gui-signature-download-tests ${_neverd_signature_test_log_args}", cmake)
        self.assertIn('"signature-download.txt": "ci-diagnostics/signature-download.txt"', gui)
        self.assertIn('"native-ui.txt": "NativeUi-qtest.txt"', gui)
        repeat = self.workflow_step_containing(gui, "Check consecutive Windows native UI runs")
        self.assertIn("success() && runner.os == 'Windows'", repeat)
        self.assertIn("set -eo pipefail", repeat)
        self.assertIn("for round in 2 3", repeat)
        self.assertIn("--no-tests=error", repeat)
        self.assertIn("-R '^NeverDGuiNativeUi$'", repeat)
        self.assertIn("NativeUiTests::cleanupTestCase", repeat)
        self.assertNotIn("until-pass", repeat)

    def test_native_desktop_input_precedes_offscreen_contracts(self):
        # A macOS permission sheet from a Python test can intercept real
        # pointer events even when the next process owns the active window.
        gui = WORKFLOW.with_name("gui.yml").read_text(encoding="utf-8")
        contracts = gui.index("ctest --test-dir build-gui")
        for report in ("native-docking.txt", "native-interactions.txt",
                       "native-hover-$sample.txt", "native-quick-start.txt"):
            with self.subTest(report=report):
                self.assertLess(gui.index(f"build-gui/ci-diagnostics/{report},txt"), contracts)

    def test_native_workbench_filters_name_existing_slots(self):
        gui = WORKFLOW.with_name("gui.yml").read_text(encoding="utf-8")
        source = (ROOT / "tools/neverd-gui/tests/WorkbenchTests.cpp").read_text(encoding="utf-8")
        slots = set(re.findall(r"\bvoid\s+(\w+)\(\)", source))
        # Both the shell array and the multiline commands end the case list
        # with QtTest's first output option.
        filters = re.findall(r"build-gui/bin/neverd-gui-tests\s+(.*?)\s+-o\s",
                             gui.replace("\\\n", " "), re.DOTALL)
        self.assertTrue(filters)
        for cases in filters:
            self.assertEqual(sorted(set(cases.split()) - slots), [])

    def test_x11_gestures_share_the_private_desktop_launcher(self):
        gui = WORKFLOW.with_name("gui.yml").read_text(encoding="utf-8")
        for name in ("Verify native docking drags", "Verify native Quick Start lifecycle"):
            with self.subTest(name=name):
                step = self.workflow_step_containing(gui, name)
                # Neither first window may race a separately started Openbox.
                self.assertIn("xvfb-run -a", step)
                self.assertIn("python tools/neverd-gui/tests/run_x11_desktop.py", step)

    def test_handoff_pr_path_filter_selects_code_not_documentation(self):
        source = WORKFLOW.with_name("harness-handoff-pr.yml").read_text(encoding="utf-8")
        triggers = source.split("\non:\n", 1)[1].split("\npermissions:", 1)[0]
        self.assertEqual(re.findall(r"(?m)^  (\w+):", triggers), ["pull_request_target"])
        self.assertIn("branches: [dev]", triggers)
        self.assertIn("types: [opened, reopened, synchronize, edited]", triggers)
        self.assertIn("github.event.changes.base", source)
        # Apply the actual ordered include/exclude list. These globs only use
        # trailing directory /** or simple filename patterns, not brace expansion.
        patterns = re.findall(r"(?m)^      - '([^']+)'$", triggers.split("    paths:\n")[1])

        def selected(path):
            match = False
            for pattern in patterns:
                if fnmatchcase(path, pattern.removeprefix("!")):
                    match = not pattern.startswith("!")
            return match

        related = (
            "tools/neverd-harness/CMakeLists.txt",
            "tools/neverd-harness/runtime/ToolHub.cpp",
            "tools/neverd-harness/gateway/Gateway.cpp",
            "tools/neverd-harness/tests/fixtures/message_codec.c",
            "tools/neverd-harness-gui/ui/Main.qml",
            "tools/neverd-harness-tui/Terminal.cpp",
            "third_party/FTXUI",
            "cmake/NeverDHarness.cmake",
            "cmake/NeverDMacHarnessDeploy.cmake",
            "plugins/neverd-harness-ui/plugin.json.in",
            "plugins/neverd-harness-ui/HarnessUiPlugin.cpp",
            "pluginsdk/gui/GuiPluginUi.h",
            "tools/neverd-gui/CMakeLists.txt",
            "tools/neverd-gui/app/MainWindow.cpp",
            "tools/neverd-gui/app/Investigation.cpp",
            "tools/neverd-gui/app/InstanceServer.h",
            "tools/neverd-gui/app/GuiPluginUiHost.cpp",
            "tools/neverd-gui/tests/HandoffTests.cpp",
            "tools/neverd-gui/mcp/GuiSessionBroker.cpp",
            "tools/neverd-mcp/Server.cpp",
            "tools/neverd-web-mcp/Server.cpp",
            "tools/common/CMakeLists.txt",
            "tools/common/binary/Backend.cpp",
            "tools/common/reading/Reading.cpp",
            "tools/common/transport/McpProtocol.h",
            "tools/common/web/Backend.cpp",
            "lib/tools/ToolRegistry.cpp",
            ".github/workflows/gui.yml",
            ".github/workflows/harness-handoff-pr.yml",
        )
        unrelated = (
            "AGENTS.md", "docs/harness-architecture.md", "docs/zh-CN/testing.md",
            "tools/neverd-harness/README.md", "tools/neverd-mcp/README.md",
            "tools/neverd-harness/runtime/notes.md", "tools/neverd-harness-gui/guide.MD",
            "plugins/neverd-harness-ui/docs/example.cpp", "tools/neverd-harness-gui/guide.rst",
            "tools/neverd-harness/runtime/Monty-LICENSE.txt", "tools/neverd-gui/app/ChromeColors.def",
            "tools/neverd-gui/app/MainWindowAppearance.cpp", "tools/neverd-gui/tests/DockingTests.cpp",
            "tools/neverd-harness-other/main.cpp", "plugins/example/example_plugin.c",
            "tools/common/symbols/ResourceLimits.h", "tools/common/web/README.md",
            "scripts/tests/fixtures/mobile/ObjCEqualityHarness.m", "lib/fast/FastPrint.cpp",
            ".github/workflows/llvm-style.yml",
        )
        self.assertEqual([path for path in related if not selected(path)], [])
        self.assertEqual([path for path in unrelated if selected(path)], [])
        self.assertTrue(any(map(selected, [*unrelated, related[1]])))

    def test_handoff_request_dispatches_only_the_live_internal_pr(self):
        source = WORKFLOW.with_name("harness-handoff-pr.yml").read_text(encoding="utf-8")
        self.assertIn("github.event.pull_request.head.repo.full_name == github.repository", source)
        self.assertIn("HEAD_REF: ${{ github.event.pull_request.head.ref }}", source)
        self.assertIn("GH_REPO: ${{ github.repository }}", source)
        self.assertIn("permissions: {}", source)
        self.assertEqual(re.findall(r"(?m)^ +([\w-]+): write$", source), ["actions"])
        self.assertNotIn("uses:", source)
        self.assertNotIn("actions/checkout", source)
        script = textwrap.dedent(source.split("        run: |\n", 1)[1])
        self.assertNotIn("${{", script)
        shell = shutil.which("bash")
        if shell is None or not shutil.which("jq"):
            self.skipTest("the metadata-only dispatcher uses bash and jq on Ubuntu")
        # Exercise the workflow's real filter without a checkout or network.
        stub = r'''
            gh() {
              case "$1" in
                api) test "$2" = "repos/$GH_REPO/pulls/$PR_NUMBER" || return 1
                     printf '%s\n' "$LIVE_PR" ;;
                workflow) printf '%s\n' "$@" >> dispatched
                          echo "https://github.com/example/project/actions/runs/42" ;;
                *) return 1 ;;
              esac
            }
        '''
        repo = "example/project"
        ref = "codex/owner's-branch+1"
        sha = "a" * 40
        head = {"repo": {"full_name": repo}, "ref": ref, "sha": sha}
        pr = {"state": "open", "base": {"ref": "dev"}, "head": head}
        for case, change in (
            ("current", {}),
            ("closed", {"state": "closed"}),
            ("retargeted", {"base": {"ref": "other"}}),
            ("superseded", {"head": {**head, "sha": "b" * 40}}),
            ("other branch", {"head": {**head, "ref": "other"}}),
            ("fork with same branch", {"head": {**head, "repo": {"full_name": "other/project"}}}),
        ):
            with self.subTest(case=case), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                (root / "event").write_text(json.dumps({"pull_request": pr}))
                env = dict(os.environ, GH_REPO=repo, HEAD_REF=ref, PR_NUMBER="7",
                           GITHUB_EVENT_PATH="event", GITHUB_STEP_SUMMARY="summary",
                           LIVE_PR=json.dumps({**pr, **change}))
                result = subprocess.run([shell, "--noprofile", "--norc", "-c", stub + script],
                                        env=env, cwd=tmp, text=True, capture_output=True, timeout=15)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                calls = root / "dispatched"
                if change:
                    self.assertFalse(calls.exists())
                else:
                    self.assertEqual(calls.read_text().splitlines(), [
                        "workflow", "run", "gui.yml", "--ref", ref, "-f", "handoff_only=true",
                        "-f", "handoff_head=" + sha])
                    self.assertIn("/actions/runs/42", (root / "summary").read_text())

    def test_harness_handoff_checks_the_real_engine_on_all_three_desktops(self):
        gui = WORKFLOW.with_name("gui.yml").read_text(encoding="utf-8")
        # The fixture SDK matrix already includes macOS. Check the linked job itself.
        handoff = gui.split("\n  handoff:\n", 1)[1]
        strategy = handoff.split("\n    steps:", 1)[0]
        self.assertEqual(
            re.findall(r"(?m)^ +- \{runner: ([^,]+), host: ([^,]+),", strategy),
            [("macos-15", "mac"), ("windows-2025", "windows"), ("ubuntu-24.04", "linux")],
        )
        self.assertIn("if: ${{ inputs.handoff_only && (!inputs.handoff_head || "
                      "inputs.handoff_head == github.sha) }}", strategy)
        concurrency = gui.split("\nconcurrency:\n", 1)[1].split("\njobs:\n", 1)[0]
        self.assertIn("inputs.handoff_only && 'desktop-handoff'", concurrency)
        self.assertIn("inputs.handoff_head != github.sha && github.run_id || github.ref", concurrency)
        self.assertIn("cancel-in-progress: true", concurrency)
        self.assertIn("max-parallel: 2", strategy)
        self.assertIn("fail-fast: false", strategy)
        self.assertIn("-DNEVERD_WORKER_REAL_ENGINE_TESTS=ON", handoff)
        verify = self.workflow_step_containing(handoff, "ctest --test-dir build-handoff")
        for check in ("--no-tests=error", "Handoff|HandoffStudy|ChangeReview|gateway_protocol",
                      "SKIP +:", "Not Run", "exit 1"):
            self.assertIn(check, verify)
        self.assertNotIn("continue-on-error:", handoff)

    def test_linked_desktop_checks_mcp_and_both_chat_routes(self):
        gui = WORKFLOW.with_name("gui.yml").read_text(encoding="utf-8")
        handoff = gui.split("\n  handoff:\n", 1)[1]
        build = self.workflow_step_containing(handoff, "python scripts/build.py build-handoff")
        for target in ("neverd-mcp-tests", "neverd-mcp-process-tests", "neverd-gui-native-ui-tests"):
            self.assertIn(target, build)
        verify = self.workflow_step_containing(handoff, "ctest --test-dir build-handoff")
        for suite in ("NeverDMCP", "NeverDMCPAnalysisQueries", "NeverDMCPSharedFile", "NeverDGuiNativeUi"):
            self.assertIn(suite, verify)
        for suite in ("KeptReads", "DeclaredRender", "SourceVariableTypes", "NativeMapping"):
            self.assertIn("NeverDWorker" + suite, verify)
        self.assertIn("NeverDMCPProcess", verify)
        for route in ("attached-worker", "external-mcp"):
            self.assertIn(route, verify)
        self.assertIn(r"PASS +: NativeUiTests::cleanupTestCase\(\)", verify)

    def test_linked_desktop_requires_terminal_evidence(self):
        gui = WORKFLOW.with_name("gui.yml").read_text(encoding="utf-8")
        handoff = gui.split("\n  handoff:\n", 1)[1]
        verify = self.workflow_step_containing(handoff, "Verify Harness terminal workspace")
        self.assertIn("set -eo pipefail", verify)
        self.assertIn("-R '^NeverDHarness[.]Terminal'", verify)
        for suite in ("Session", "Inspection", "Mouse", "History", "EvidencePages"):
            self.assertIn(suite, verify)
        self.assertIn("NeverDHarness[.]Terminal$suite +[. ]*Passed", verify)

    def test_fixture_desktop_uses_the_pinned_llvm_for_checksums(self):
        gui = WORKFLOW.with_name("gui.yml").read_text(encoding="utf-8")
        desktop = gui.split("\n  desktop:\n", 1)[1].split("\n  terminal:\n", 1)[0]
        checkout = self.workflow_step_containing(desktop, "git submodule update --init")
        self.assertIn("third_party/llvm-project", checkout)
        llvm = self.workflow_step_containing(desktop, "cmake -S third_party/llvm-project/llvm")
        self.assertIn("-DLLVM_INCLUDE_EXAMPLES=OFF", llvm)
        self.assertIn("--target LLVMSupport LLVMTargetParser", llvm)
        workbench = self.workflow_step_containing(desktop, "cmake -S tools/neverd-gui -B build-gui")
        self.assertIn('-DLLVM_DIR="$GITHUB_WORKSPACE/build-gui-llvm/lib/cmake/llvm"', workbench)

    def test_harness_desktop_jobs_check_out_the_pinned_terminal_library(self):
        gui = WORKFLOW.with_name("gui.yml").read_text(encoding="utf-8")
        for job, source in (("desktop", "tools/neverd-gui"), ("terminal", "tools/neverd-harness-tui"),
                            ("handoff", ".")):
            with self.subTest(job=job):
                steps = re.split(r"\n  \w+:\n", gui.split(f"\n  {job}:\n", 1)[1], maxsplit=1)[0]
                configure = steps.index(f"cmake -S {source} ")
                self.assertRegex(steps[:configure], r"git submodule update --init --depth 1 "
                                                   r"(?:third_party/\S+ )*third_party/FTXUI\b")

    def test_native_harness_terminal_requires_the_saved_session_test_on_both_hosts(self):
        gui = WORKFLOW.with_name("gui.yml").read_text(encoding="utf-8")
        self.assert_manually_dispatched(gui)
        terminal = gui.split("\n  terminal:\n", 1)[1].split("\n  handoff:\n", 1)[0]
        self.assertIn("if: ${{ inputs.terminal_only && !inputs.harness_chat_only && !inputs.handoff_only }}", terminal)
        self.assertCountEqual(re.findall(r"(?m)^          - runner: (\S+)$", terminal),
                              ["macos-15", "windows-2025"])
        self.assertIn("-DNEVERD_HARNESS_TEST_CLI=", terminal)
        self.assertIn("cmake --build build-terminal --target neverd-harness-tui", terminal)
        # A passing --help or an empty CTest selection cannot qualify a native session.
        test = self.workflow_step_containing(terminal, "Resume a saved chat, open worker evidence and ask a follow-up")
        self.assertIn("--no-tests=error", test)
        self.assertIn("-R '^NeverDHarness[.]TerminalSession$'", test)

    def test_harness_chat_uses_three_native_runners_without_live_profiles(self):
        gui = WORKFLOW.with_name("gui.yml").read_text()
        self.assertIn("uses: ./.github/workflows/harness-chat.yml", gui)
        self.assertIn("if: ${{ inputs.harness_chat_only }}", gui)
        self.assertIn("!inputs.harness_chat_only", gui)
        source = WORKFLOW.with_name("harness-chat.yml").read_text()
        self.assert_manually_dispatched(source, callable=True)
        for runner in ("windows-2025", "macos-15", "ubuntu-24.04"):
            self.assertIn("runner: " + runner, source)
        for needle in ("fail-fast: false", "persist-credentials: false",
                       "contents: read", "scripts/build.py", "--no-tests=error",
                       "ChatAutomatic", "ChatMemory", "ChatEffort", "ChatEffort.preflight",
                       "ChatEffort.evidence", "ChatEffort.judge", 'check_cases(4, "ChatEffort",',
                       "ChatBudgetTests", "ChatRelease", "ChatResumeTests", "ChatLongPanelTests",
                       "ChatCompactionQuality", "ChatQuality",
                       "ChatDiagnostics", "ChatSideDiagnostics",
                       "ChatArena", "ChatStudies", "--output-junit",
                       "--test-output-size-passed", "len(set(ids))", "--show-only=json-v1",
                       "registered != wanted", 'row.get("status") != "run"',
                       "ChatDeepSeekPolicy", "ChatCsvContinuation", "ChatJsonRestart",
                       "ChatStudyContracts", "ChatPanelContracts", "ChatSummaryTimeout",
                       "ChatDeepSeek.context", "ChatDeepSeek.deadlines", "ChatDeepSeek.responses",
                       "ChatDeepSeek.messages", "ChatDeepSeek.chat-completions",
                       "check_cases(457", "check_cases(151", "check_cases(299",
                       "harness-chat-${{ runner.os }}-${{ matrix.lane }}-"):
            self.assertIn(needle, source)
        for needle in ("--live", "secrets.", "continue-on-error:", "pull_request:"):
            self.assertNotIn(needle, source)
        # Even an exact inventory check would miss a lane removed from the matrix.
        matrix = re.search(r"^        lane: \[([^\]]+)\]", source, re.M)
        lanes = re.findall(r'^              "(\w+)": """', source, re.M)
        self.assertCountEqual(matrix[1].split(", "), lanes)
        self.assertCountEqual(lanes, ["provider", "replay", "panel"])
        self.assertIn("runner: [ubuntu-24.04, macos-15, windows-2025]", source)
        # Registration and case accounting must each cover the complete
        # provider inventory exactly once.
        inventory, audit = source.split("def check_cases(", 1)
        for section in (inventory, audit):
            self.assertCountEqual(re.findall(r"\bChatEffort(?:\.\w+)?\b", section),
                                  ["ChatEffort", "ChatEffort.preflight",
                                   "ChatEffort.evidence", "ChatEffort.judge"])

    def test_mobile_requires_manual_dispatch(self):
        self.assert_manually_dispatched(WORKFLOW.with_name("mobile.yml").read_text())

    def test_dispatched_arm64_component_builds_keep_backend_owners(self):
        arm64 = WORKFLOW.with_name("arm64-native-build.yml").read_text(encoding="utf-8")
        self.assert_manually_dispatched(arm64)
        for backend, runner in (("kvm", "ubuntu-24.04-arm"), ("whp", "windows-11-arm")):
            self.assertIn(f"- backend: {backend}\n            runner: {runner}\n", arm64)
        self.assertIn("--target NeverDEmulationNative", arm64)
        self.assertNotIn("NeverDEmulationNative", WORKFLOW.read_text(encoding="utf-8"))

    def test_workflow_declares_all_three_test_profiles(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        matrix_source = source.split("        include:\n", 1)[1].split(
            "\n    steps:", 1
        )[0]
        expected_profiles = {
            "Linux x64": (
                "runner: ubuntu-24.04",
                "test_profile: linux-semantic",
                "exclude_labels: '^NeverDPatchFullTests$'",
                "python: python3",
            ),
            "macOS arm64": (
                "runner: macos-15",
                "test_profile: macos-patch",
                "exclude_labels: '^NeverDSemanticTests$'",
                "python: python3",
            ),
            "Windows x64": (
                "runner: windows-latest",
                "test_profile: windows-focused",
                "exclude_labels: '^NeverD(Semantic|PatchFull)Tests$'",
                "python: python",
            ),
        }

        self.assertEqual(matrix_source.count("test_profile:"), len(expected_profiles))
        for matrix_name, expected_fields in expected_profiles.items():
            entry_marker = f"          - name: {matrix_name}\n"
            with self.subTest(matrix_name=matrix_name):
                self.assertEqual(matrix_source.count(entry_marker), 1)
                entry = matrix_source.split(entry_marker, 1)[1].split(
                    "\n          - name:", 1
                )[0]
                for expected_field in expected_fields:
                    self.assertIn(f"            {expected_field}\n", f"{entry}\n")

    def test_workflow_audits_json_then_uses_the_approved_expression(self):
        source = WORKFLOW.read_text(encoding="utf-8")

        def named_step(step_name):
            step_marker = f"      - name: {step_name}\n"
            self.assertEqual(source.count(step_marker), 1)
            return source.split(step_marker, 1)[1].split("\n      - name:", 1)[0]

        audit_step = named_step("Audit and select test profile")
        audit_contract = (
            "id: inventory",
            "ctest --test-dir build-ci --build-config Release --show-only=json-v1 |",
            '"$PYTHON" scripts/audit_ci_test_inventory.py',
            '--profile "$TEST_PROFILE"',
            '--exclude-label-regex "$EXCLUDE_LABELS"',
            '--matrix-name "$MATRIX_NAME"',
            "EXCLUDE_LABELS: ${{ matrix.exclude_labels }}",
            "MATRIX_NAME: ${{ matrix.name }}",
            "PYTHON: ${{ matrix.python }}",
            "TEST_PROFILE: ${{ matrix.test_profile }}",
        )
        for expected in audit_contract:
            with self.subTest(step="audit", expected=expected):
                self.assertIn(expected, audit_step)

        run_step = named_step("Run selected test profile")
        run_contract = (
            '--label-exclude "$EXCLUDE_LABELS"',
            '--output-junit "$PWD/build-ci/ctest-results.xml"',
            '--output-log "$PWD/ctest.log"',
            'ctest_status="$?"',
            'printf \'%s\\n\' "$ctest_status" > build-ci/ctest-exit-status.txt',
            'exit "$ctest_status"',
            "EXCLUDE_LABELS: ${{ steps.inventory.outputs.label_exclude }}",
            "TEST_PARALLEL: ${{ matrix.parallel }}",
        )
        for expected in run_contract:
            with self.subTest(step="run", expected=expected):
                self.assertIn(expected, run_step)

        self.assertNotIn("EXPECTED_TESTS", run_step)
        self.assertNotIn("sed -nE", run_step)
        self.assertIn("cmake -E rm -f", run_step)
        self.assertLess(run_step.index("cmake -E rm -f"), run_step.index("ctest --test-dir"))
        for stale_file in ("ctest-results.xml", "ctest-exit-status.txt", "ctest-outcomes.json"):
            self.assertIn(stale_file, run_step.split("set +e", 1)[0])

        outcome_step = named_step("Audit selected test outcomes")
        self.assertIn("always() && steps.inventory.outcome == 'success'", outcome_step)
        for expected in (
            '"$PYTHON" scripts/audit_ci_test_results.py audit',
            "--inventory build-ci/ctest-inventory.json",
            "--junit build-ci/ctest-results.xml",
            "--ctest-status build-ci/ctest-exit-status.txt",
            "--output build-ci/ctest-outcomes.json",
            '--profile "$TEST_PROFILE"',
            '--exclude-label-regex "$EXCLUDE_LABELS"',
        ):
            self.assertIn(expected, outcome_step)

        tool_step = named_step("Verify CTest outcome tooling")
        self.assertIn('"$PYTHON" scripts/audit_ci_test_results.py check-tool', tool_step)
        self.assertLess(source.index("Verify CTest outcome tooling"), source.index("Verify Debug and Release target flags"))

        artifact_step = named_step("Upload CTest execution evidence")
        self.assertIn("always() && steps.inventory.outcome == 'success'", artifact_step)
        for expected in ("ctest-inventory.json", "ctest-results.xml", "ctest-exit-status.txt", "ctest-outcomes.json", "ctest.log"):
            self.assertIn(expected, artifact_step)
        self.assertNotIn("continue-on-error", run_step)

    def test_workflow_runs_each_profile_past_failures_on_every_host(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        strategy = source.split("    strategy:\n", 1)[1].split("\n    steps:", 1)[0]
        self.assertIn("      fail-fast: false\n", strategy)

        step_marker = "      - name: Run selected test profile\n"
        self.assertEqual(source.count(step_marker), 1)
        run_step = source.split(step_marker, 1)[1].split("\n      - name:", 1)[0]
        self.assertIn("set -o pipefail", run_step)
        # One failure must not hide the results of the cases behind it.
        self.assertNotIn("--stop-on-failure", run_step)
        self.assertIn("--output-on-failure", run_step)

    # The corpus is several hundred pinned real binaries, and the only thing
    # that puts them under test is this flag.  Losing it costs nothing that any
    # test would notice, which is why the workflow's own text is checked.
    def test_workflow_configures_and_verifies_the_pinned_binary_corpus(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        self.assertIn("submodules: recursive", source)

        verify_marker = "      - name: Verify the pinned binary corpus\n"
        self.assertEqual(source.count(verify_marker), 1)
        verify_step = source.split(verify_marker, 1)[1].split("\n      - name:", 1)[0]
        for line in ("windows-eh", "rust-eh", "go-eh", "cxx-itanium-eh", "objc-eh"):
            with self.subTest(line=line):
                self.assertIn(line, verify_step)
        self.assertIn("exit 1", verify_step)

        configure_marker = "      - name: Configure Release build\n"
        configure_step = source.split(configure_marker, 1)[1].split(
            "\n      - name:", 1
        )[0]
        self.assertIn("-DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON", configure_step)
        # Placed before the configure that depends on it, so a checkout which
        # did not bring the submodule says so instead of failing in CMake.
        self.assertLess(source.index(verify_marker), source.index(configure_marker))

    def test_workflow_configures_and_explicitly_smokes_the_native_example_plugin(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        configure_step = self.workflow_step_containing(
            source, "cmake -S . -B build-ci -G Ninja"
        )
        self.assertIn("-DNEVERD_BUILD_PLUGINS=ON", configure_step)

        plugin_step = self.workflow_step_containing(
            source, "build-ci/bin/neverd plugins"
        )
        required_contract = (
            "plugins --list --json",
            "json.load(sys.stdin)",
            'plugin.get("name") == "Example Plugin"',
            'plugin.get("kind") == "native"',
            'plugins --run "Example Plugin"',
        )
        for expected in required_contract:
            with self.subTest(expected=expected):
                self.assertIn(expected, plugin_step)

    def test_workflow_does_not_rescan_the_automatic_native_plugin_directory(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        plugin_step = self.workflow_step_containing(
            source, "build-ci/bin/neverd plugins"
        )
        self.assertNotIn("--plugin-dir build-ci/bin/plugins", plugin_step)

    def test_example_plugins_share_the_cross_generator_output_contract(self):
        helper_source = CMAKE_HELPERS.read_text(encoding="utf-8")
        helper_contract = (
            "function(set_neverd_plugin_output_directories target)",
            "if(CMAKE_CONFIGURATION_TYPES)",
            "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/$<CONFIG>/plugins",
            "${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/$<CONFIG>/plugins",
            "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/plugins",
            "${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/plugins",
            'LIBRARY_OUTPUT_DIRECTORY "${_library_dir}"',
            'RUNTIME_OUTPUT_DIRECTORY "${_runtime_dir}"',
        )
        for expected in helper_contract:
            with self.subTest(expected=expected):
                self.assertIn(expected, helper_source)

        for target, path in (
            ("example_plugin", EXAMPLE_PLUGIN_CMAKE),
            ("semantic_plugin", SEMANTIC_PLUGIN_CMAKE),
        ):
            source = path.read_text(encoding="utf-8")
            with self.subTest(target=target):
                self.assertEqual(
                    source.count(f"set_neverd_plugin_output_directories({target})"),
                    1,
                )
                self.assertNotIn("LIBRARY_OUTPUT_DIRECTORY", source)
                self.assertNotIn("RUNTIME_OUTPUT_DIRECTORY", source)

    def test_shared_plugin_runtime_links_the_platform_dynamic_loader(self):
        with tempfile.TemporaryDirectory(prefix="neverd-sdk-link-") as directory:
            root = Path(directory)
            source = textwrap.dedent(f"""\
                cmake_minimum_required(VERSION 3.20)
                project(SdkLoaderDependency LANGUAGES CXX)
                add_library(capstone_static INTERFACE)
                # Avoid fetching SQLite in this configure-only project.
                add_library(NeverDProjectDatabase INTERFACE)
                include("{CMAKE_HELPERS.as_posix()}")
                # CMAKE_DL_LIBS can be empty on the host running this test.
                set(CMAKE_DL_LIBS neverd_test_loader)
                add_subdirectory("{(ROOT / "lib/sdk").as_posix()}" sdk)
                get_target_property(direct neverd_shared LINK_LIBRARIES)
                get_target_property(exported neverd_shared INTERFACE_LINK_LIBRARIES)
                if(NOT CMAKE_DL_LIBS IN_LIST direct)
                  message(FATAL_ERROR "neverd_shared must link CMAKE_DL_LIBS")
                endif()
                if(CMAKE_DL_LIBS IN_LIST exported)
                  message(FATAL_ERROR "neverd_shared must not export CMAKE_DL_LIBS")
                endif()
                """)
            (root / "CMakeLists.txt").write_text(source, encoding="utf-8")
            self.assert_link_configuration(root)

    def test_native_example_documents_and_registers_its_event_handler(self):
        source = EXAMPLE_PLUGIN_SOURCE.read_text(encoding="utf-8")
        for expected in (
            "neverd_plugins_dispatch_event()",
            "pointers in its payload are borrowed",
            "NEVERD_EVT_BINARY_LOADED",
            "Evt->Data.BinaryLoaded.Path",
            ".Event = exampleEvent",
        ):
            with self.subTest(expected=expected):
                self.assertIn(expected, source)

    def test_workflow_still_builds_the_unfiltered_default_target(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        step_marker = "      - name: Build default targets\n"
        command = 'python scripts/build.py build-ci --config Release --parallel "$BUILD_PARALLEL"'
        self.assertEqual(source.count(step_marker), 1)
        self.assertEqual(source.count(command), 1)
        build_section = source.split(step_marker, 1)[1].split("\n      - name:", 1)[0]
        self.assertEqual(build_section.count(command), 1)
        self.assertNotIn("--target", build_section)

    def test_prebuild_shares_only_this_runs_platform_compiler_cache(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        jobs = source.split("\n  build-and-test:\n", 1)[1].split("\n  native-cpu:\n", 1)[0]
        prebuild, profile = jobs.split("\n  test-profiles:\n", 1)
        self.assertIn("needs: repository-checks", prebuild)
        self.assertIn("needs: [repository-checks, build-and-test]", profile)
        self.assertIn("!cancelled() && needs.repository-checks.result == 'success'", profile)
        for key in ("ci-platforms", "ci-build-env", "ci-configure", "ci-configure-env"):
            self.assertRegex(prebuild, rf"&{key}(?: \|)?\n")
            self.assertIn(f"*{key}\n", profile)
        self.assertIn("SCCACHE_MULTILEVEL_CHAIN: disk,gha", prebuild)
        cache = prebuild.split("- &ci-cache\n", 1)[1].split("\n      - ", 1)[0]
        version = re.search(r"version: 'v(\d+)\.(\d+)\.(\d+)'", cache)
        self.assertIsNotNone(version)
        self.assertGreaterEqual(
            tuple(map(int, version.groups())), (0, 18, 0),
            "A read-only GHA level must not disable writes to the disk artifact",
        )
        self.assertIn("SCCACHE_IDLE_TIMEOUT: '0'", prebuild)
        self.assertIn("SCCACHE_IGNORE_SERVER_IO_ERROR: '1'", prebuild)
        backend = self.workflow_step_containing(prebuild, "--target x86_64-softmmu")
        self.assertIn("if: runner.os == 'Windows'", backend)
        self.assertLess(prebuild.index(backend), prebuild.index("Compile the shared pipeline"))
        upload = self.workflow_step_containing(prebuild, "Share compiler entries")
        restore = self.workflow_step_containing(profile, "Restore this platform's compiler entries")
        artifact = "ci-objects-${{ matrix.test_profile }}"
        self.assertIn(f"name: {artifact}\n", upload)
        self.assertIn(f"pattern: {artifact}\n", restore)
        for step in (upload, restore):
            self.assertIn("path: ${{ runner.temp }}/neverd-objects\n", step)
            self.assertNotIn("build-ci/", step)
        for option in ("run-id:", "github-token:", "repository:"):
            self.assertNotIn(option, restore)
        self.assertLess(profile.index(restore), profile.index("      - *ci-cache\n"))
        for step in ("Build default targets", "Run emulation regressions",
                     "Run selected test profile", "Audit selected test outcomes"):
            self.assertNotIn(f"- name: {step}\n", prebuild)
            self.assertIn(f"- name: {step}\n", profile)

    def test_workflow_caches_but_still_source_builds_llvm(self):
        source = WORKFLOW.read_text(encoding="utf-8")

        self.assertIn("SCCACHE_GHA_ENABLED: 'true'", source)
        self.assertIn("mozilla-actions/sccache-action@", source)
        self.assertIn("-DCMAKE_C_COMPILER_LAUNCHER=sccache", source)
        self.assertIn("-DCMAKE_CXX_COMPILER_LAUNCHER=sccache", source)
        matrix = source.split("  build-and-test:\n", 1)[1].split("  native-cpu:\n", 1)[0]
        self.assertIn("submodules: recursive", matrix)
        for name in ("Linux x64", "macOS arm64", "Windows x64"):
            self.assertIn(f"          - name: {name}\n", matrix)
        for workflow in WORKFLOW.parent.glob("*.yml"):
            with self.subTest(workflow=workflow.name):
                text = workflow.read_text(encoding="utf-8")
                self.assertNotIn("NEVERD_LLVM_PREBUILT", text)
                self.assertNotIn("use_prebuilt_llvm", text)

    def test_build_guides_use_only_the_integrated_llvm_fork(self):
        guides = [ROOT / "README.md", *sorted((ROOT / "docs").glob("*/project.md"))]
        self.assertEqual(len(guides), 11)
        for guide in guides:
            with self.subTest(guide=guide):
                text = guide.read_text(encoding="utf-8")
                self.assertNotIn("prebuilt-llvm.md", text)
                self.assertNotIn("NEVERD_LLVM_PREBUILT", text)
        overview = (ROOT / "docs/testing.md").read_text(encoding="utf-8")
        details = (ROOT / "docs/testing-details.md").read_text(encoding="utf-8")
        self.assertIn("NeverDSBFSolanaModelTests NeverDSBFIntegrationTests", details)
        self.assertNotIn("-E 'SBFIntegration'", overview)
        self.assertNotIn("-E 'SBFIntegration'", details)

    def test_macos_unicorn_runs_in_full_ci_and_on_its_own(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        dispatch = source.split("      macos_unicorn_only:\n", 1)[1].split(
            "\n      native_source_eh_only:\n", 1
        )[0]
        self.assertIn("default: false", dispatch)
        self.assertIn("inputs.macos_unicorn_only && '-macos-unicorn'", source)
        for name in ("repository-checks", "source-provenance", "build-and-test",
                     "test-profiles", "windows-context-oracle"):
            header = self.workflow_job(source, name).split("    runs-on:", 1)[0]
            self.assertIn("!inputs.macos_unicorn_only", header, name)

        job = self.workflow_job(source, "macos-unicorn")
        self.assertIn("needs: repository-checks", job)
        self.assertIn("inputs.macos_unicorn_only || needs.repository-checks.result == 'success'", job)
        self.assertIn("runs-on: macos-15", job)
        self.assertIn('"$(uname -m)" != arm64', job)
        self.assertIn("ARCHFLAGS: -arch arm64", job)
        self.assertNotIn("continue-on-error", job)
        self.assertIn("git submodule update --init --depth 1 -- third_party/unicorn", job)
        for flag in ("-DCMAKE_BUILD_TYPE=Release", "-DUNICORN_ARCH=x86",
                     "-DUNICORN_BUILD_TESTS=ON", "HAVE_PTHREAD_JIT_PROTECT 1"):
            self.assertIn(flag, job)
        self.assertIn("build-unicorn-macos/test_x86_page_links test_return_to_until", job)
        nested = self.workflow_step_containing(job, "build-unicorn-macos/test_nested_run")
        for case in ("test_nested_error", "test_nested_code_buffer",
                     "test_request_in_callback", "test_run_in_fetch_hook"):
            self.assertIn(case, nested)

    def test_native_exception_source_dispatch_requires_each_applicable_fixture(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        native = source.split("  native-source-eh:\n", 1)[1]
        dispatch = source.split("      native_source_eh_only:\n", 1)[1].split("      native_cpu_only:\n", 1)[0]
        self.assertIn("default: false", dispatch)
        full = source.split("  build-and-test:\n", 1)[1].split("    steps:\n", 1)[0]
        self.assertIn("!inputs.native_source_eh_only", full)
        oracle = source.split("  windows-context-oracle:\n", 1)[1].split("    runs-on:", 1)[0]
        self.assertIn("!inputs.native_source_eh_only", oracle)
        self.assertIn("if: ${{ inputs.native_source_eh_only }}", native)

        for runner, owner, pattern, minimum in (
            ("windows-latest", "NeverDMsvcSourceEHTests", "MsvcSourceEH.*", 7),
            ("macos-15", "NeverDItaniumSourceEHTests",
             "ItaniumSourceEH.*-*WithGCC:*.TheGraphDrawsTheCallsOfOneRowAsOneBlock", 24),
        ):
            row = native.split("- runner: " + runner, 1)[1].split("- runner:", 1)[0]
            self.assertIn("owner: " + owner, row)
            self.assertIn("filter: '" + pattern + "'", row)
            self.assertIn("minimum: " + str(minimum), row)

        self.assertIn('--target neverd copy_sigs "${{ matrix.owner }}" NeverDGoSourceEHTests', native)
        self.assertEqual(native.count("scripts/run_gtest_qualification.py"), 2)
        self.assertIn("--filter 'GoSourceEH.*' --min-tests 3", native)
        go = self.workflow_step_containing(native, "Compare native Go defer, panic and recovery traces")
        self.assertIn("!cancelled() && steps.source_eh_build.outcome == 'success'", go)
        self.assertIn("if-no-files-found: error", native)

    def test_native_cpu_dispatch_keeps_default_ci_and_requires_selected_native_evidence(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        native = source.split("  native-cpu:\n", 1)[1].split(
            "  build-and-test:\n", 1
        )[0]
        self.assertIn(
            "github.event_name == 'workflow_dispatch' && inputs.native_cpu_only",
            native,
        )
        self.assertIn("inputs.native_cpu_backend == 'kvm' && 'ubuntu-24.04' || 'windows-latest'", native)
        self.assertIn("SCCACHE_GHA_ENABLED: 'true'", native)
        self.assertIn("mozilla-actions/sccache-action@", native)
        self.assertIn("-DCMAKE_C_COMPILER_LAUNCHER=sccache", native)
        self.assertIn("-DCMAKE_CXX_COMPILER_LAUNCHER=sccache", native)
        self.assertIn("-DNEVERD_EMULATION_BACKEND_UNICORN=OFF", native)
        self.assertIn("-DNEVERD_ENABLE_SEMANTIC_TESTS=OFF", native)
        self.assertIn("scripts/run_native_cpu_ci.py", native)
        self.assertIn("NEVERD_NATIVE_CPU_BACKEND: ${{ inputs.native_cpu_backend }}", native)
        self.assertIn('--require-"$NEVERD_NATIVE_CPU_BACKEND"', native)
        self.assertIn("scripts/prepare_kvm_ci.py", native)
        self.assertIn("build-ci-native/native-evidence/device-access.json", native)
        self.assertLess(native.index("scripts/prepare_kvm_ci.py"),
                        native.index("scripts/run_native_cpu_ci.py"))
        self.assertIn("inputs.native_cpu_backend == 'kvm' && 'clang' || 'cl'", native)
        self.assertIn("inputs.native_cpu_backend == 'kvm' && 'clang++' || 'cl'", native)
        linux_tools = native.split("      - name: Install Linux native CPU build tooling\n", 1)[1].split(
            "      - name: Enable the native CPU MSVC toolchain\n", 1)[0]
        self.assertIn("runner.os == 'Linux'", linux_tools)
        self.assertIn("signed-by=/usr/share/keyrings/neverd-llvm.asc", linux_tools)
        self.assertIn("clang-21 lld-21", linux_tools)
        self.assertIn('/usr/lib/llvm-21/bin >> "$GITHUB_PATH"', linux_tools)
        self.assertIn("inputs.native_driver_tests", native)
        self.assertIn("driver_args+=(--with-drivers)", native)
        self.assertIn("scripts/build_wdk_driver_fixtures.py", native)
        self.assertIn("-C build-ci-native/driver-fixtures/fixtures.cmake", native)
        self.assertLess(native.index("scripts/build_wdk_driver_fixtures.py"),
                        native.index("cmake -S . -B build-ci-native"))
        self.assertIn("build-ci-native/driver-fixtures/build-manifest.json", native)
        self.assertNotIn("build-ci-native/driver-packages/", native)
        self.assertNotIn("build-ci-native/driver-fixtures/kit/", native)
        self.assertIn(
            '-DNEVERD_ENABLE_DRIVER_EMULATION="$NEVERD_NATIVE_DRIVER_TESTS"',
            native,
        )
        self.assertIn("native-evidence/", native)
        full = source.split("  build-and-test:\n", 1)[1].split(
            "  native-cpu:\n", 1
        )[0]
        self.assertIn("!inputs.native_cpu_only", full)
        self.assertNotIn("-DNEVERD_ENABLE_SEMANTIC_TESTS=OFF", full)
        dispatch = source.split("      native_cpu_only:\n", 1)[1].split(
            "\npermissions:", 1
        )[0]
        self.assertIn("default: false", dispatch)
        transport = dispatch.split("      native_cpu_backend:\n", 1)[1].split(
            "      native_driver_tests:\n", 1)[0]
        self.assertIn("type: choice", transport)
        self.assertIn("default: whp", transport)
        self.assertIn("- whp\n", transport)
        self.assertIn("- kvm\n", transport)

    @unittest.skipUnless(shutil.which("bash"), "Bash is required to execute the CI step")
    def test_native_cache_startup_falls_back_without_hiding_configure_failures(self):
        source = WORKFLOW.read_text(encoding="utf-8")
        step = self.workflow_step_containing(
            source, "Check native compiler cache availability"
        )
        self.assertLess(source.index("Configure the native CPU profile"),
                        source.index("Check native compiler cache availability"))
        self.assertLess(source.index("Check native compiler cache availability"),
                        source.index("Build and verify native CPU owners"))
        self.assertNotIn("continue-on-error", step)
        script = textwrap.dedent(step.split("        run: |\n", 1)[1])
        commands = r'''
            sccache() {
              printf '%s\n' "$@" > "$RUNNER_TEMP/cache.args"
              printf '%s\n' 'startup failed: https://cache.invalid/?cache-token=secret'
              return "$CACHE_STATUS"
            }
            cmake() {
              printf '%s\n' "$@" > "$RUNNER_TEMP/cmake.args"
              return "$CMAKE_STATUS"
            }
        '''
        for cache_status, cmake_status in ((0, 0), (1, 0), (1, 69)):
            with (
                self.subTest(cache=cache_status, cmake=cmake_status),
                tempfile.TemporaryDirectory(prefix="neverd-cache-probe-") as directory,
            ):
                root = Path(directory)
                result = subprocess.run(
                    [shutil.which("bash"), "-e", "-o", "pipefail", "-c",
                     textwrap.dedent(commands) + script],
                    env={**os.environ, "RUNNER_TEMP": root.as_posix(),
                         "CACHE_STATUS": str(cache_status),
                         "CMAKE_STATUS": str(cmake_status)},
                    capture_output=True,
                    text=True,
                    timeout=15,
                )
                self.assertEqual(result.returncode, cmake_status,
                                 result.stdout + result.stderr)
                self.assertEqual((root / "cache.args").read_text().splitlines(),
                                 ["--zero-stats"])
                self.assertNotIn("cache-token", result.stdout + result.stderr)
                self.assertIn("cache-token", (root / "neverd-sccache-probe.log").read_text())
                if cache_status:
                    self.assertIn("::warning::", result.stdout)
                    self.assertEqual((root / "cmake.args").read_text().splitlines(),
                                     ["-S", ".", "-B", "build-ci-native",
                                      "-DCMAKE_C_COMPILER_LAUNCHER=",
                                      "-DCMAKE_CXX_COMPILER_LAUNCHER="])
                else:
                    self.assertFalse((root / "cmake.args").exists())

    def test_native_host_setup_keeps_four_hosts_separate_from_fault_diagnostics(self):
        host = WORKFLOW.with_name("native-host-probe.yml").read_text(encoding="utf-8")
        self.assertEqual(host.count("          - backend:"), 4)
        for backend, arch, runner in (
            ("kvm", "X64", "ubuntu-24.04"),
            ("kvm", "ARM64", "ubuntu-24.04-arm"),
            ("whp", "X64", "windows-latest"),
            ("whp", "ARM64", "windows-11-arm"),
        ):
            with self.subTest(backend=backend, arch=arch):
                self.assertIn(
                    f"          - backend: {backend}\n"
                    f"            arch: {arch}\n"
                    f"            runner: {runner}\n", host)
        self.assertIn("fail-fast: false", host)
        self.assert_manually_dispatched(host)
        self.assertIn("--backend ${{ matrix.backend }} --arch ${{ matrix.arch }}", host)
        self.assertIn("name: native-host-${{ matrix.backend }}-${{ matrix.arch }}", host)
        self.assertIn("build-native-host-probe/summary.json", host)
        self.assertLess(host.index("scripts/prepare_kvm_ci.py --output"),
                        host.index("python scripts/probe_native_host.py"))
        self.assertNotIn("--require-setup", host)
        self.assertNotIn("Temporary", host)

        diagnostic = WORKFLOW.with_name("native-fault-observations.yml").read_text(
            encoding="utf-8")
        self.assertIn("  workflow_dispatch:\n", diagnostic)
        self.assertNotIn("  pull_request:\n", diagnostic)
        self.assertNotIn("  push:\n", diagnostic)
        self.assertIn("scripts/diagnostics/RepFaultProbe.cpp", diagnostic)
        self.assertIn("WindowsAlignmentNative.RunsOriginalFaultAndRetryExecutable", diagnostic)

    def test_third_party_actions_are_pinned_to_commit_shas(self):
        uses = re.compile(r"^[ \t]*(?:- )?uses:\s+(\S+)")
        mutable = []
        paths = sorted((ROOT / ".github").rglob("*.yml"))
        paths += sorted((ROOT / ".github").rglob("*.yaml"))
        for path in paths:
            for lineno, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
                match = uses.match(line.split(" #", 1)[0].rstrip())
                if match is None:
                    continue
                reference = match.group(1)
                if reference.startswith("./"):
                    if "@" in reference:
                        mutable.append(
                            f"{path.relative_to(ROOT).as_posix()}:{lineno}: {reference}")
                    continue
                revision = reference.rsplit("@", 1)[-1] if "@" in reference else ""
                if re.fullmatch(r"[0-9a-f]{40}", revision):
                    continue
                mutable.append(
                    f"{path.relative_to(ROOT).as_posix()}:{lineno}: {reference}")
        self.assertEqual(mutable, [])

    def test_workflows_keep_fork_controlled_definitions_out(self):
        # These events load the workflow from the pull request merge commit,
        # which a fork controls. pull_request_target and workflow_run load the
        # default-branch file instead, so they stay under the checks below.
        forbidden_triggers = {"pull_request", "pull_request_review",
                              "pull_request_review_comment"}
        untrusted_checkout = (
            "github.event.pull_request.head.sha",
            "github.event.workflow_run.head_sha",
            "github.event.workflow_run.head_repository",
        )
        failures = []
        paths = sorted((ROOT / ".github").rglob("*.yml"))
        paths += sorted((ROOT / ".github").rglob("*.yaml"))
        for path in paths:
            source = path.read_text(encoding="utf-8")
            relative = path.relative_to(ROOT).as_posix()
            if "\non:\n" not in source:
                continue
            block = source.split("\non:\n", 1)[1]
            block = re.split(r"(?m)^[A-Za-z]", block, maxsplit=1)[0]
            triggers = set(re.findall(r"(?m)^  ([a-z_]+):", block))
            failures.extend(
                f"{relative}: {trigger} executes a fork-controlled workflow file"
                for trigger in sorted(triggers & forbidden_triggers))
            if "pull_request_target" in triggers and "actions/checkout@" in source:
                failures.append(
                    f"{relative}: pull_request_target checks out a repository")
            failures.extend(
                f"{relative}: checks out {expression}"
                for expression in untrusted_checkout if expression in source)
        self.assertEqual(failures, [])
