import hashlib
import copy
import io
import json
import itertools
from pathlib import Path
import signal
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from scripts.prepare_sbf_corpus import prepare
from scripts.run_sbf_corpus import execute, main, qualify, read_events, sample_process_group_usage, summarize
from scripts.sbf_corpus_common import load_manifest, verify_artifact
from scripts.summarize_sbf_corpus import comparable, make_contract_report, make_report


class SbfCorpusTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.payload = b"synthetic, not an ELF\0"
        self.row = {"name": "fixture", "file": "fixture.so", "asset_id": 1,
                    "url": "https://github.com/example/corpus/releases/download/snapshot/fixture.so",
                    "size": len(self.payload), "sha256": hashlib.sha256(self.payload).hexdigest(),
                    "onchain_size": len(self.payload) + 3,
                    "onchain_sha256": hashlib.sha256(self.payload + b"\0\0\0").hexdigest(),
                    "loader": "loader-v2"}
        self.manifest = {"schema": 1, "repository": "example/corpus", "release_tag": "snapshot",
                         "profile": {"cluster": "mainnet-beta", "slot": None}, "artifacts": [self.row]}
        self.path = self.root / "manifest.json"

    def save(self):
        self.path.write_text(json.dumps(self.manifest))

    def test_missing_asset_does_not_fetch_without_opt_in(self):
        self.save()
        with patch("urllib.request.urlopen") as fetch:
            with self.assertRaises(FileNotFoundError):
                prepare(self.path, self.root / "cache")
            fetch.assert_not_called()

    def test_exact_bytes_and_reconstructed_padding_are_both_authenticated(self):
        path = self.root / "fixture.so"
        path.write_bytes(self.payload)
        verify_artifact(path, self.row)
        wrong = dict(self.row, onchain_sha256="0" * 64)
        with self.assertRaisesRegex(ValueError, "onchain"):
            verify_artifact(path, wrong)
        path.write_bytes(self.payload[:-1] + b"x")
        with self.assertRaisesRegex(ValueError, "mismatch"):
            verify_artifact(path, self.row)

    def test_stale_single_program_url_is_rejected(self):
        self.row["url"] = self.row["url"].replace("/snapshot/", "/old-program/")
        self.save()
        with self.assertRaisesRegex(ValueError, "pinned snapshot"):
            load_manifest(self.path)

    def test_traversal_duplicate_and_bad_sizes_are_rejected(self):
        for change in ({"file": "../fixture.so"}, {"name": "../escape"}, {"name": ".."},
                       {"size": -1}, {"size": True}, {"onchain_size": 1}):
            with self.subTest(change=change):
                self.manifest["artifacts"] = [dict(self.row, **change)]
                self.save()
                with self.assertRaises(ValueError):
                    load_manifest(self.path)
        self.manifest["artifacts"] = [self.row, self.row]
        self.save()
        with self.assertRaisesRegex(ValueError, "duplicate"):
            load_manifest(self.path)

    def test_truncated_fetch_is_not_published(self):
        self.save()
        from io import BytesIO
        with patch("urllib.request.urlopen", return_value=BytesIO(self.payload[:-1])):
            with self.assertRaisesRegex(ValueError, "mismatch"):
                prepare(self.path, self.root / "cache", fetch=True)
        self.assertEqual(list((self.root / "cache").iterdir()), [])

    @unittest.skipUnless(sys.platform != "win32", "POSIX signal observation")
    def test_signal_retains_completed_decode_and_marks_active_stage(self):
        source = ("import json,os,signal\n"
                  "print(json.dumps({'stage':'decode','state':'passed','details':{'slots':2}}),flush=True)\n"
                  "print(json.dumps({'stage':'solana','state':'started'}),flush=True)\n"
                  "os.kill(os.getpid(),signal.SIGSEGV)\n")
        result = execute([sys.executable, "-c", source], self.root / "signal", 5, 1024 ** 3)
        self.assertEqual(result["signal"], signal.SIGSEGV)
        self.assertEqual(result["stages"]["decode"]["state"], "passed")
        self.assertEqual(result["stages"]["solana"]["state"], "crashed")
        self.assertEqual(result["stages"]["verification"]["state"], "not_run")

    def test_deadline_does_not_erase_prior_evidence(self):
        source = ("import json,time\n"
                  "print(json.dumps({'stage':'load','state':'passed'}),flush=True)\n"
                  "print(json.dumps({'stage':'highir','state':'started'}),flush=True)\n"
                  "time.sleep(60)\n")
        result = execute([sys.executable, "-c", source], self.root / "deadline", 0.3, 1024 ** 3)
        self.assertEqual(result["stop_reason"], "timeout")
        self.assertEqual(result["stages"]["load"]["state"], "passed")
        self.assertEqual(result["stages"]["highir"]["state"], "timeout")

    def test_group_memory_counts_compiler_children_without_other_requests(self):
        with patch("scripts.run_sbf_corpus.subprocess.run",
                   return_value=SimpleNamespace(stdout="1234 10 0:00.01 clang\n1234 20 0:00.30 clang child\n9999 9000 1:20.00 other\n")):
            self.assertEqual(sample_process_group_usage(1234)["rss_bytes"], 30 * 1024)
            self.assertIsNone(sample_process_group_usage(42))

    def test_clean_exit_between_polls_still_has_a_deadline(self):
        for elapsed, expected in ((60.0, "passed"), (60.089, "timeout")):
            with self.subTest(elapsed=elapsed), patch("scripts.run_sbf_corpus.subprocess.Popen") as popen, \
                    patch("scripts.run_sbf_corpus.time.monotonic", side_effect=[0.0, elapsed]):
                popen.return_value.poll.return_value = 0
                popen.return_value.wait.return_value = 0
                result = execute(["fixture"], self.root / "exit", 60, 1024 ** 3)
                self.assertEqual(result["exit_code"], 0)
                self.assertEqual(result["elapsed_seconds"], elapsed)
                self.assertEqual(result["process_state"], expected)
                self.assertEqual(result["stop_reason"], None if expected == "passed" else "timeout")

    def test_worker_deadline_keeps_output_but_does_not_start_compiler(self):
        (self.root / self.row["file"]).write_bytes(self.payload)
        def emitted(command, *args):
            self.assertEqual(command[0], "worker", "must not compile an over-budget emission")
            Path(command[-1].removeprefix("--output=")).write_bytes(b"source")
            return {"process_state": "timeout", "exit_code": 0, "stop_reason": "timeout",
                    "stages": {"c": {"state": "passed"}}}
        with patch("scripts.run_sbf_corpus.execute", side_effect=emitted) as run, \
                patch("scripts.run_sbf_corpus.shutil.which", return_value="compiler"):
            row = qualify(self.row, self.manifest, Path("worker"), self.root,
                          self.root / "results", ["c"], 60, 1024 ** 3, compile_sources=True)
        self.assertEqual(run.call_count, 1)
        self.assertEqual(row["requests"]["c"]["output_bytes"], 6)
        self.assertEqual(row["requests"]["c"]["compilation"]["state"], "not_run")

    def test_native_object_needs_a_timely_exit_and_nonempty_output(self):
        (self.root / self.row["file"]).write_bytes(self.payload)
        def compile_or_emit(command, *args):
            if command[0] == "compiler":
                Path(command[-1]).write_bytes(payload)
                return {"process_state": stop or "passed", "exit_code": 0, "stop_reason": stop}
            Path(command[-1].removeprefix("--output=")).write_bytes(b"source")
            return {"process_state": "passed", "stages": {"c": {"state": "passed"}}}
        for payload, stop, expected in ((b"object", None, "passed"), (b"object", "timeout", "timeout"),
                                        (b"", None, "failed")):
            with self.subTest(expected=expected), \
                    patch("scripts.run_sbf_corpus.execute", side_effect=compile_or_emit), \
                    patch("scripts.run_sbf_corpus.shutil.which", return_value="compiler"), \
                    patch("scripts.run_sbf_corpus.subprocess.check_output", return_value="fixture\n"):
                row = qualify(self.row, self.manifest, Path("worker"), self.root,
                              self.root / "reports", ["c"], 60, 1024 ** 3, compile_sources=True)
                compiled = row["requests"]["c"]["compilation"]
                self.assertEqual(compiled["state"], expected)
                self.assertEqual(compiled["object_sha256"], hashlib.sha256(payload).hexdigest())
                self.assertEqual(summarize([row])["native_compilation"]["c"], {expected: 1})
                self.assertFalse((self.root / "reports/fixture/c.native.o").exists())

    def test_cpu_observation_retains_only_live_owned_children(self):
        with patch("scripts.run_sbf_corpus.subprocess.run",
                   return_value=SimpleNamespace(stdout="1234 10 0:00.01 clang\n1234 20 0:12.30 compiler child\n9999 9000 1:20.00 other\n")):
            self.assertEqual(sample_process_group_usage(1234)["processes"], [
                {"rss_bytes": 10 * 1024, "cpu_time_text": "0:00.01", "executable": "clang"},
                {"rss_bytes": 20 * 1024, "cpu_time_text": "0:12.30", "executable": "compiler child"}])

    def test_macos_observer_selects_the_owned_group_before_collecting_usage(self):
        with patch("scripts.run_sbf_corpus.sys.platform", "darwin"), patch(
                "scripts.run_sbf_corpus.subprocess.run",
                return_value=SimpleNamespace(stdout="1234 20 0:12.30 compiler child\n")) as run:
            self.assertEqual(sample_process_group_usage(1234)["rss_bytes"], 20 * 1024)
            self.assertEqual(run.call_args.args[0],
                             ["ps", "-g", "1234", "-o", "pgid=,rss=,time=,comm="])

    @unittest.skipUnless(sys.platform != "win32", "POSIX process-group accounting")
    def test_child_memory_exhaustion_keeps_the_completed_prefix(self):
        child = "import time; data=bytearray(96*1024*1024); time.sleep(60)"
        source = ("import json,subprocess,sys,time\n"
                  "print(json.dumps({'stage':'load','state':'passed'}),flush=True)\n"
                  "print(json.dumps({'stage':'highir','state':'started'}),flush=True)\n"
                  f"subprocess.Popen([sys.executable,'-c',{child!r}])\n"
                  "time.sleep(60)\n")
        result = execute([sys.executable, "-c", source], self.root / "child-memory",
                         5, 80 * 1024 * 1024)
        self.assertEqual(result["stop_reason"], "memory_budget_exhausted")
        self.assertEqual(result["stages"]["load"]["state"], "passed")
        self.assertEqual(result["stages"]["highir"]["state"], "memory_budget_exhausted")

    def test_success_exit_without_terminal_event_cannot_pass(self):
        result = execute([sys.executable, "-c", "print('partial garbage')"],
                         self.root / "empty", 5, 1024 ** 3)
        self.assertEqual(result["exit_code"], 0)
        self.assertEqual(result["stages"]["decode"]["state"], "not_run")

    def test_cancellation_keeps_the_completed_prefix(self):
        directory = self.root / "cancel"
        cancellation = threading.Event()
        def cancel_when_started():
            deadline = time.monotonic() + 3
            while time.monotonic() < deadline:
                path = directory / "events.jsonl"
                if path.exists() and "highir" in path.read_text():
                    break
                time.sleep(0.01)
            cancellation.set()
        thread = threading.Thread(target=cancel_when_started, daemon=True)
        thread.start()
        source = ("import json,time\n"
                  "print(json.dumps({'stage':'decode','state':'passed'}),flush=True)\n"
                  "print(json.dumps({'stage':'highir','state':'started'}),flush=True)\n"
                  "time.sleep(60)\n")
        result = execute([sys.executable, "-c", source], directory, 5, 1024 ** 3, cancellation)
        thread.join()
        self.assertEqual(result["stages"]["decode"]["state"], "passed")
        self.assertEqual(result["stages"]["highir"]["state"], "cancelled")

    def test_explicit_cancellation_is_not_overwritten_by_an_elapsed_deadline(self):
        cancellation = threading.Event()
        cancellation.set()
        clock = itertools.chain([0], itertools.repeat(2))
        with patch("scripts.run_sbf_corpus.time.monotonic", side_effect=lambda: next(clock)):
            result = execute([sys.executable, "-c", "import time; time.sleep(60)"],
                             self.root / "cancel-and-deadline", 1, 1024 ** 3, cancellation)
        self.assertEqual(result["stop_reason"], "cancelled")
        self.assertEqual(result["process_state"], "cancelled")

    def test_report_budget_keeps_already_flushed_events(self):
        path = self.root / "events.jsonl"
        prefix = json.dumps({"stage": "decode", "state": "passed"}) + "\n"
        path.write_text(prefix + "x" * 1000)
        with patch("scripts.run_sbf_corpus.LIMITS", SimpleNamespace(max_report_bytes=len(prefix) + 5)):
            events = read_events(path)
        self.assertEqual(events, [{"stage": "decode", "state": "passed"}])

    def test_final_poll_checks_report_size_and_preserves_completed_stages(self):
        event = json.dumps({"stage": "decode", "state": "passed"}) + "\n"
        limits = SimpleNamespace(max_report_bytes=len(event), max_output_bytes=1024)
        def worker(*args, **kwargs):
            kwargs["stdout"].buffer.write((event + "x").encode())
            return SimpleNamespace(poll=lambda: 0, wait=lambda: 0)
        with patch("scripts.run_sbf_corpus.subprocess.Popen", side_effect=worker), \
                patch("scripts.run_sbf_corpus.LIMITS", limits):
            result = execute(["fixture"], self.root / "final-size", 60, 1024 ** 3)
        self.assertEqual(result["stages"]["decode"]["state"], "passed")
        self.assertEqual(result["process_state"], "report_budget_exhausted")

    def test_nonfinite_timeout_is_not_a_budget(self):
        for value in ("nan", "inf"):
            argv = ["run", "--worker", "worker", "--cache", "cache", "--output", "out", "--timeout", value]
            with self.subTest(value=value), patch.object(sys, "argv", argv), \
                    patch.object(sys, "stderr", io.StringIO()) as message, self.assertRaises(SystemExit):
                main()
            self.assertIn("finite", message.getvalue())

    def test_rss_samples_distinguish_zero_missing_and_unattempted(self):
        rows = [{"integrity": "passed", "requests": {
            "c": {"process_state": "passed", "peak_sampled_rss_bytes": 0,
                  "compilation": {"state": "timeout", "peak_sampled_rss_bytes": 4096}},
            "rust": {"process_state": "passed", "peak_sampled_rss_bytes": None,
                     "compilation": {"state": "not_run"}},
            "analysis": {"process_state": "cancelled"}}}]
        self.assertEqual(summarize(rows)["rss_samples"], {
            "c": {"zero": 1}, "rust": {"missing": 1}, "c-compile": {"positive": 1}})

    def test_each_callx_kind_receives_only_its_contracts(self):
        cache = self.root / "cache"
        cache.mkdir()
        (cache / self.row["file"]).write_bytes(self.payload)
        with patch("scripts.run_sbf_corpus.execute",
                   side_effect=lambda *args: {"process_state": "timeout", "stages": {}}) as run:
            result = qualify(self.row, self.manifest, Path("worker"), cache,
                             self.root / "results",
                             ["callx-contexts", "callx-entry-closure", "callx-relocated-closure",
                              "callx-qualification"],
                             60, 8 * 1024 ** 3, assume_valid_contiguous_input=True,
                             assume_zero_heap_word=True, assume_never_returning_syscalls=True)
        context, entry, relocated, native = [c.args[0] for c in run.call_args_list]
        for flag in ("--assume-valid-contiguous-input", "--assume-zero-heap-word"):
            self.assertIn(flag, context)
            self.assertNotIn(flag, entry)
        self.assertIn("--assume-never-returning-syscalls", entry)
        self.assertFalse([flag for flag in relocated if flag.startswith("--assume-")])
        self.assertTrue(relocated[-1].endswith("callx-relocated-closure.json"))
        self.assertFalse([s for s in native if s.startswith(("--assume-", "--path-", "--trace-"))])
        self.assertTrue(native[-1].endswith("callx-qualification.json"))
        self.assertEqual(result["requests"]["callx-entry-closure"]["process_state"], "timeout")

    def test_native_qualification_sums_only_complete_worker_counts(self):
        kind = "callx-qualification"
        def request(state, count):
            stage = {"state": "passed", "details": {
                "site_count": count, "conditional_targets": count - 2,
                "conditional_exclusions": 1, "unresolved": 1}}
            return {"integrity": "passed", "requests": {
                kind: {"process_state": state, "stages": {kind: stage}}}}
        report = summarize([request("passed", 4), request("timeout", 6), request("passed", 5)])
        self.assertNotIn("callx_site_coverage", report)
        self.assertEqual(report["callx_qualification"], {
            "measured_queries": 2, "site_count": 9, "conditional_targets": 5,
            "conditional_exclusions": 2, "unresolved": 2})

    def test_wrong_hash_never_starts_worker(self):
        cache = self.root / "cache"
        cache.mkdir()
        (cache / "fixture.so").write_bytes(b"wrong")
        with patch("scripts.run_sbf_corpus.execute") as run:
            result = qualify(self.row, self.manifest, Path("missing-worker"), cache,
                             self.root / "results", ["analysis"], 1, 1024 ** 3)
            run.assert_not_called()
        self.assertEqual(result["integrity"], "failed")
        self.assertTrue((self.root / "results/fixture/result.json").exists())

    def test_export_success_does_not_count_as_native_compilation_success(self):
        rows = [{"integrity": "passed", "requests": {
            "c": {"process_state": "passed", "stages": {"c": {"state": "passed"}},
                  "compilation": {"state": "timeout"}},
            "rust": {"process_state": "passed", "stages": {"rust": {"state": "passed"}},
                     "compilation": {"state": "passed"}}}},
            {"integrity": "failed", "requests": {}}]
        summary = summarize(rows)
        self.assertEqual(summary["requests"]["c"]["c"], {"passed": 1, "not_run": 1})
        self.assertEqual(summary["native_compilation"]["c"], {"timeout": 1, "not_run": 1})
        self.assertEqual(summary["native_compilation"]["rust"], {"passed": 1, "not_run": 1})

    def report(self, requests):
        budgets = {"jobs": 2, "timeout_seconds_per_request": 5,
                   "sampled_rss_bytes_per_request": 8 << 30, "output_bytes": 512 << 20}
        return {"identity": {"manifest_sha256": "manifest", "worker_sha256": "worker",
                             "head": "rev", "expected_artifacts": 1, "budgets": budgets},
                "artifacts": [{**self.row, "profile": self.manifest["profile"],
                               "integrity": "passed", "requests": requests}]}

    def test_compare_rechecks_old_clean_exits_without_rewriting_receipts(self):
        before = self.report({"c": {
            "process_state": "passed", "elapsed_seconds": 5, "peak_sampled_rss_bytes": None,
            "stages": {"c": {"state": "passed"}},
            "compilation": {"state": "passed", "exit_code": 0, "object_sha256": "kept",
                            "elapsed_seconds": 5, "peak_sampled_rss_bytes": 0}}})
        after = copy.deepcopy(before)
        after["artifacts"][0]["requests"]["c"]["compilation"]["elapsed_seconds"] = 5.089
        original = copy.deepcopy(after)
        report, failed = make_report(before, after, "a", "b")
        self.assertEqual(after, original)
        self.assertEqual([f[:4] for f in failed],
                         [("fixture", "c", "compilation", "elapsed_over_limit")])
        self.assertIn("5.089", failed[0][4])
        self.assertIn("| c 输出 | 1/1 | 1/1 |", report)
        self.assertIn("| c-compile | 1/1 | 0/1 |", report)
        self.assertIn("| c | 0 | 0 | 1 |", report)
        self.assertIn("| c-compile | 0 | 1 | 0 |", report)
        req = after["artifacts"][0]["requests"]["c"]
        req["compilation"].update(state="timeout", stop_reason="timeout")
        req.update(elapsed_seconds=6, stop_reason="cancelled")
        _, failed = make_report(before, after, "a", "b")
        self.assertEqual([f[3] for f in failed], ["cancelled", "timeout"])

    def test_compare_keeps_zero_sites_distinct_from_late_query(self):
        kind = "callx-qualification"
        details = {"site_count": 0, "conditional_targets": 0, "conditional_exclusions": 0, "unresolved": 0}
        before = self.report({kind: {"process_state": "passed", "elapsed_seconds": 4,
                                     "stages": {kind: {"state": "passed", "details": details}}}})
        after = copy.deepcopy(before)
        after["artifacts"][0]["requests"][kind]["elapsed_seconds"] = 6
        report, failed = make_report(before, after, "a", "b")
        self.assertEqual([f[:4] for f in failed], [("fixture", kind, "process", "elapsed_over_limit")])
        self.assertIn("| 修复前 | 1/1 | 0 | 0 | 0 | 0 |", report)
        self.assertIn("| 修复后 | 0/1 | — | — | — | — |", report)
        self.assertNotIn("c 输出 |", report)

    def test_compare_rechecks_context_deadline_before_aggregating(self):
        counts = {"sites": 3, "with_target": 2, "with_singleton": 2, "with_target_set": 0}
        kind = "callx-contexts"
        before = self.report({kind: {"process_state": "passed", "elapsed_seconds": 4,
                                     "stages": {kind: {"state": "passed",
                                                       "details": {"site_coverage": counts}}}}})
        after = copy.deepcopy(before)
        after["identity"]["callx_heap_precondition"] = "zero_initial_heap_word"
        after["artifacts"][0]["requests"][kind]["elapsed_seconds"] = 6
        text, failed = make_contract_report(before, after, "a", "b")
        self.assertIn("| zero_initial_heap_word | 0 | 缺少测量 |", text)
        self.assertEqual([f[3] for f in failed], ["elapsed_over_limit"])

    def test_comparison_does_not_require_unrelated_details_or_count_skipped_compilers(self):
        kind = "callx-contexts"
        stage = {"state": "passed", "details": {"site_coverage": {"sites": 1, "with_target": 1}}}
        before = self.report({kind: {"process_state": "passed", "stages": {kind: stage}},
                              "rust": {"process_state": "passed", "stages": {"rust": {"state": "passed"}},
                                       "compilation": {"state": "not_run"}}})
        after = copy.deepcopy(before)
        after["artifacts"][0]["requests"]["rust"]["compilation"]["state"] = "passed"
        report, failed = make_report(before, after, "a", "b")
        self.assertEqual(failed, [])
        self.assertIn("| rust-compile | 未运行 | 1/1 |", report)

    def test_comparison_rejects_changed_inputs_profiles_and_budgets(self):
        report = {"identity": {"manifest_sha256": "pinned", "expected_artifacts": 1,
                               "budgets": {"timeout": 60}},
                  "artifacts": [{"file": "fixture.so", "sha256": "input",
                                 "profile": {"loader": "loader-v2"}, "requests": {"analysis": {}}}]}
        comparable(report, copy.deepcopy(report))
        changed = copy.deepcopy(report)
        changed["identity"]["budgets"]["timeout"] = 120
        with self.assertRaisesRegex(ValueError, "budgets"):
            comparable(report, changed)
        changed = copy.deepcopy(report)
        changed["artifacts"][0]["profile"]["loader"] = "loader-v3"
        with self.assertRaisesRegex(ValueError, "profiles"):
            comparable(report, changed)
        changed = copy.deepcopy(report)
        changed["artifacts"] = []
        with self.assertRaises(ValueError):
            comparable(report, changed)

    def test_contract_comparison_counts_only_measured_sites_and_matches_samples(self):
        counts = {"sites": 7, "with_target": 3, "with_singleton": 2, "with_target_set": 2}
        request = {"process_state": "passed", "stages": {
            "callx-contexts": {"state": "passed", "details": {"site_coverage": counts}}}}
        rows = [{"name": name, "file": name + ".so", "sha256": name,
                 "profile": {"loader": "loader-v3"}, "integrity": "passed",
                 "requests": {"callx-contexts": copy.deepcopy(request)}} for name in ("a", "b", "c")]
        budgets = {"jobs": 2, "timeout_seconds_per_request": 60,
                   "sampled_rss_bytes_per_request": 8 << 30, "output_bytes": 512 << 20}
        before = {"identity": {"manifest_sha256": "manifest", "worker_sha256": "worker",
                               "expected_artifacts": 3, "budgets": budgets}, "artifacts": rows}
        # MedIR finishes for one sample even if neither contextual query does.
        extra = copy.deepcopy(rows[0])
        extra.update(name="d", file="d.so", sha256="d")
        extra["requests"]["callx-contexts"] = {"process_state": "timeout", "stages": {
            "cfg_medir": {"state": "passed", "details": {"coverage": {
                "unresolved_indirect_calls": 5, "callx_sites_proven_unreachable_from_program_entry": 5}}}}}
        rows.append(extra)
        before["identity"]["expected_artifacts"] = len(rows)
        after = copy.deepcopy(before)
        after["identity"]["callx_heap_precondition"] = "zero_initial_heap_word"
        after["identity"]["callx_runtime_precondition"] = "catalogued_never_syscalls_do_not_return"
        after["artifacts"][0]["requests"]["callx-contexts"]["process_state"] = "timeout"
        del rows[1]["requests"]["callx-contexts"]["stages"]["callx-contexts"]["details"]
        after["artifacts"].reverse()
        self.assertEqual(summarize(rows)["callx_site_coverage"],
                         {"measured_queries": 2, "sites": 14, "with_target": 6,
                          "with_singleton": 4, "with_target_set": 4})
        report, missing = make_contract_report(before, after, "default.json", "conditional.json")
        self.assertIn("| 默认 | 2 | 6/14 | 1 | 3/7 | 6/26 |", report)
        self.assertIn("| zero_initial_heap_word + catalogued_never_syscalls_do_not_return | 2 | 6/14 | 1 | 3/7 |", report)
        self.assertIn("已核实 4/4 个样本的静态清单，共 26 个待分析位点", report)
        self.assertIn("已证明 5 个位点从程序入口不可达", report)
        self.assertIn("8 个尚无目标证据，已核实清单中另有 12 个位点缺少查询结果", report)
        self.assertEqual([(row[0], row[3]) for row in missing],
                         [("a", "timeout"), ("b", "missing_site_counts"), ("d", "timeout"), ("d", "timeout")])
        self.assertNotIn("独立入口查询", report)
        partial = copy.deepcopy(before)
        partial["artifacts"][-1]["requests"]["callx-contexts"]["stages"] = {}
        other = copy.deepcopy(partial)
        other["identity"]["callx_heap_precondition"] = "zero_initial_heap_word"
        incomplete, _ = make_contract_report(partial, other, "before", "after")
        self.assertIn("| 默认 | 2 | 6/14 | 2 | 6/14 | 清单不全 |", incomplete)
        mismatched = copy.deepcopy(after)
        coverage = mismatched["artifacts"][0]["requests"]["callx-contexts"]["stages"]["cfg_medir"]["details"]["coverage"]
        coverage["unresolved_indirect_calls"] = 6
        with self.assertRaisesRegex(ValueError, "different CALLX site denominators"):
            make_contract_report(before, mismatched, "default.json", "conditional.json")
        with self.assertRaisesRegex(ValueError, "analysis conditions differ"):
            comparable(before, after)
        runtime_only = copy.deepcopy(before)
        runtime_only["identity"]["callx_runtime_precondition"] = (
            "catalogued_never_syscalls_do_not_return")
        with self.assertRaisesRegex(ValueError, "analysis conditions differ"):
            comparable(before, runtime_only)
        runtime_report, _ = make_contract_report(
            before, runtime_only, "default.json", "runtime.json")
        self.assertIn("catalogued_never_syscalls_do_not_return", runtime_report)
        after["identity"]["worker_sha256"] = "other"
        with self.assertRaisesRegex(ValueError, "same worker"):
            make_contract_report(before, after, "default.json", "conditional.json")

    def test_contract_report_separates_entry_closure_from_context_and_medir(self):
        budgets = {"jobs": 2, "timeout_seconds_per_request": 60,
                   "sampled_rss_bytes_per_request": 8 << 30, "output_bytes": 512 << 20}
        context = {"process_state": "passed", "stages": {
            "cfg_medir": {"state": "passed", "details": {"coverage": {
                "unresolved_indirect_calls": 7, "callx_sites_proven_unreachable_from_program_entry": 1}}},
            "callx-contexts": {"state": "passed", "details": {
                "site_coverage": {"sites": 7, "with_target": 2}}}}}
        entry = {"process_state": "passed", "stages": {"callx-entry-closure": {
            "state": "passed", "details": {"closed": True, "proven_unreachable": 4}}}}
        relocated = {"process_state": "passed", "stages": {"callx-relocated-closure": {
            "state": "passed", "details": {"closed": True, "proven_unreachable": 3}}}}
        rows = [{"name": name, "file": name + ".so", "sha256": name, "profile": {},
                 "integrity": "passed", "requests": {"callx-contexts": copy.deepcopy(context),
                                                    "callx-entry-closure": copy.deepcopy(entry),
                                                    "callx-relocated-closure": copy.deepcopy(relocated)}}
                for name in ("a", "b")]
        before = {"identity": {"manifest_sha256": "manifest", "worker_sha256": "worker",
                               "expected_artifacts": 2, "budgets": budgets}, "artifacts": rows}
        after = copy.deepcopy(before)
        after["identity"]["callx_heap_precondition"] = "zero_initial_heap_word"
        after["identity"]["callx_runtime_precondition"] = "catalogued_never_syscalls_do_not_return"
        after["artifacts"][0]["requests"]["callx-contexts"]["process_state"] = "timeout"
        after["artifacts"][0]["requests"]["callx-entry-closure"]["stages"][
            "callx-entry-closure"]["details"] = {"closed": False, "proven_unreachable": 0}
        # A successful stage does not override a later process failure.
        after["artifacts"][1]["requests"]["callx-entry-closure"]["process_state"] = "timeout"
        report, missing = make_contract_report(before, after, "before", "after")
        self.assertIn("已证明 2 个位点从程序入口不可达", report)
        self.assertIn("| 默认 | 2 | 4/14 | 1 | 2/7 | 4/14 |", report)
        self.assertIn("| 1 | 默认 | 2 | 2 | 0 | 8 |", report)
        self.assertIn("| 2 | catalogued_never_syscalls_do_not_return | 1 | 0 | 1 | 0 |", report)
        # The premise-conditioned closure has its own table and takes no host contract.
        relocated_table = report[report.index("## 重定位代码地址闭包"):]
        self.assertIn("| 1 | 无 | 2 | 2 | 0 | 6 |", relocated_table)
        self.assertIn("| 2 | 无 | 2 | 2 | 0 | 6 |", relocated_table)
        self.assertEqual([(r[0], r[2], r[3]) for r in missing],
                         [("a", "callx-contexts", "timeout"), ("b", "callx-entry-closure", "timeout")])
        # Only the entry request completed MedIR for a; neither context query did.
        before["artifacts"][0]["requests"]["callx-contexts"] = {"process_state": "timeout", "stages": {}}
        requests = after["artifacts"][0]["requests"]
        requests["callx-entry-closure"]["stages"]["cfg_medir"] = requests["callx-contexts"]["stages"].pop("cfg_medir")
        report, _ = make_contract_report(before, after, "before", "after")
        self.assertIn("| 默认 | 1 | 2/7 | 1 | 2/7 | 2/14 |", report)
        after["artifacts"][1]["requests"]["callx-contexts"]["process_state"] = "timeout"
        report, _ = make_contract_report(before, after, "before", "after")
        self.assertIn("| 0 | 缺少测量 | 0 | 缺少测量 | 缺少测量 |", report)
        after["artifacts"][0]["requests"]["callx-entry-closure"]["stages"][
            "callx-entry-closure"]["details"]["proven_unreachable"] = 1
        with self.assertRaisesRegex(ValueError, "invalid callx-entry-closure counts"):
            make_contract_report(before, after, "before", "after")


if __name__ == "__main__":
    unittest.main()
