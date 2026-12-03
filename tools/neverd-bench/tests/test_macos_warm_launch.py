from collections import Counter
from contextlib import ExitStack
import itertools
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest
from unittest import mock

BENCH = Path(__file__).resolve().parents[1] / "sigprof"
with mock.patch.object(sys, "path", [str(BENCH), *sys.path]):
    import macos_warm_launch as launch
    import macos_warm_report as report


class WarmLaunchAnalysis(unittest.TestCase):
    def test_switch_does_not_change_warm_file_metadata(self):
        with tempfile.TemporaryDirectory() as directory:
            p = Path(directory)
            name = "libneverd.dylib"
            ids = {}
            for side in ("A", "B"):
                (p / side).mkdir()
                f = p / side / name
                f.write_bytes(side.encode())
                ids[side] = launch.identity(f)
            switch = launch.WarmPath(p)
            for side in ("A", "A", "B", "A", "B", "B"):
                switch.select(side)
                self.assertEqual(launch.identity(switch.live / name), ids[side])
            switch.select(None)
            self.assertTrue(all(launch.identity(p / k / name) == v for k, v in ids.items()))

    def test_control_inodes_are_independent_and_old_records_still_report(self):
        with tempfile.TemporaryDirectory() as directory, ExitStack() as patches:
            root = Path(directory)
            scratch = root / "trial"
            scratch.mkdir()
            (root / "bin").mkdir()
            for name in ("before", "after", "bin/neverd", "probe", "marked"):
                (root / name).write_text(name)
            args = SimpleNamespace(build=root, baseline_sdk=root / "before",
                                   candidate_sdk=root / "after", image=root / "probe",
                                   function="fixture", rounds=2, pairs=4, control_load=False,
                                   quiet_wait=0, entry_counters=False)
            ticks = itertools.count(1)
            clock = mock.Mock()
            clock.ticks.side_effect = lambda: (next(ticks), 0, 1, 0)

            def observe(clock, argv, env, marked, errors, *, entry_counters):
                sdk = Path(env["DYLD_LIBRARY_PATH"]) / "libneverd.dylib"
                Path(argv[-1]).write_text("output")
                errors.write_text(f"dyld[1]: <uuid> {sdk}\n")
                return dict(inode=sdk.stat().st_ino, wall_ms=3, pre_main_ms=1, main_ms=1,
                            teardown_ms=1, spawn_to_birth_ms=0, exit_to_observer_ms=0)

            patches.enter_context(mock.patch.object(launch, "prepare", return_value=(clock, root / "marked")))
            patches.enter_context(mock.patch.object(launch, "observe", side_effect=observe))
            patches.enter_context(mock.patch.object(launch.subprocess, "run"))
            patches.enter_context(mock.patch.object(launch.time, "sleep"))
            patches.enter_context(mock.patch.object(launch.os, "getloadavg", return_value=(0, 0, 0), create=True))
            patches.enter_context(mock.patch.object(launch, "ambient", return_value=.1))
            path = root / "raw.jsonl"
            with path.open("w") as output:
                launch.measure(args, scratch, output)
            rows = [json.loads(line) for line in path.read_text().splitlines()]
            samples = [r for r in rows if r["event"] == "sample"]
            inodes = {side: {r["inode"] for r in samples if r["side"] == side}
                      for side in ("A", "B", "A1", "A2")}
            self.assertTrue(all(len(ids) == 1 for ids in inodes.values()))
            self.assertEqual(len(set.union(*inodes.values())), 4)
            for kind in ("stock", "marked"):
                uses = Counter(r["side"] for r in samples if r["kind"] == kind)
                self.assertEqual(uses, {"A": 8, "B": 8, "A1": 4, "A2": 4})

            current = report.summarize(path, draws=8)
            del rows[0]["sdk_sha256"]
            for row in samples:
                if row["side"] == "A1":
                    row["side"] = "A"
            path.write_text("".join(json.dumps(r) + "\n" for r in rows))
            self.assertEqual(current["groups"], report.summarize(path, draws=8)["groups"])

    def test_file_residency_distinguishes_page_replacement_from_net_change(self):
        before = {"a": (1, 2, 0b110), "b": (3, 4, 0)}
        after = {"a": (7, 8, 0b011), "b": (9, 10, 0)}
        changes = launch.macos_file_pages.changes(before, after)
        self.assertEqual(changes["a"], {"before_ticks": [1, 2], "at_entry_ticks": [7, 8],
                                        "resident_before": 2, "resident_at_entry": 2,
                                        "became_resident": 1, "became_nonresident": 1})
        self.assertEqual(changes["b"]["became_resident"], 0)

    def test_ambient_conditions_measured_independently(self):
        def classify(name, before, during, after):
            return report.load_class(dict(condition=name, before=before, during=during, after=after))
        self.assertEqual(classify("ambient", .1, .38, .15), "quiet")
        self.assertEqual(classify("busy", .96, .99, .99), "busy")
        self.assertEqual(classify("quiet", .98, 1, .99), "unclassified")
        self.assertEqual(classify("ambient", .1, .95, .98), "unclassified")

    def test_quiet_wait_keeps_the_last_windows_and_records_timeouts(self):
        def measure(values):
            user = idle = 0
            ticks = [(0, 0, 0, 0)]
            for value in values:
                user += value
                idle += 100 - value
                ticks.append((user, 0, idle, 0))
            clock = mock.Mock()
            clock.ticks.side_effect = ticks
            with mock.patch.object(launch.time, "sleep"), mock.patch.object(launch.time, "monotonic", return_value=0):
                return launch.settled_ambient(clock, 3 * len(values))

        before, windows, settled = measure([90, 10, 20, 30])
        self.assertEqual([round(100 * value) for value in windows], [10, 20, 30])
        self.assertAlmostEqual(before, .2)
        self.assertTrue(settled)
        before, _, settled = measure([30, 30, 40])
        self.assertLess(before, report.QUIET_BACKGROUND_MAX)
        self.assertFalse(settled)
        self.assertEqual(report.load_class(dict(condition="quiet", before=before, during=.4,
                                                after=.1, quiet_settled=settled)), "unclassified")

    def test_same_wall_tail_for_all_components(self):
        keys = ("pre_main_ms", "main_ms", "teardown_ms", "exit_to_observer_ms")
        rows = [dict(zip(keys, [1, 1, 0, 0])) for _ in range(100)]
        for i in range(3):
            rows[i]["main_ms"] += 50
        for i in range(3, 5):
            rows[i]["exit_to_observer_ms"] += 100
        for row in rows:
            row["wall_ms"] = sum(row.values())
            row["spawn_to_birth_ms"] = 0
        for row in rows[:5]:
            row["pre_main_ms"] += 4
            row["wall_ms"] += 4
            row["spawn_to_birth_ms"] = 1
        excess = report.tail_components(rows)
        self.assertEqual(excess["main_ms"], 30)
        self.assertEqual(excess["exit_to_observer_ms"], 40)
        self.assertEqual(excess["spawn_to_birth_ms"], 1)
        self.assertEqual(excess["birth_to_main_ms"], 3)
        self.assertEqual(sum(excess[k] for k in keys), excess["wall_ms"])

    def test_entry_bounds_keep_unobserved_gate_time_uncertain(self):
        row = dict(birth_to_main_ms=100, cpu_at_entry_ms=21, cpu_at_stop_ms=22,
                   runnable_at_entry_ms=70, runnable_at_stop_ms=90,
                   probe_to_gate_ms=2, gate_to_observer_ms=3)
        self.assertEqual(report.entry_bounds(row),
                         {"cpu_ms": (19, 21), "ready_ms": (64, 71), "other_ms": (10, 15)})
        row["gate_to_observer_ms"] = 30
        bounds = report.entry_bounds(row)
        self.assertEqual(bounds["other_ms"], (10, 32))
        row["runnable_at_entry_ms"] = 120
        with self.assertRaises(ValueError):
            report.entry_bounds(row)

    def test_observer_delays_and_slow_child_lifetimes_select_different_launches(self):
        pairs = []
        for i in range(100):
            spawn = 100 if i < 2 else 1
            observer = 100 if 2 <= i < 5 else 0
            main = 43 if 5 <= i < 10 else 3
            lifetime = 2 + main + 1
            row = dict(spawn_to_birth_ms=spawn, pre_main_ms=spawn + 2, main_ms=main,
                       teardown_ms=1, exit_to_observer_ms=observer, lifetime_ms=lifetime,
                       wall_ms=spawn + lifetime + observer)
            pairs.append((row, row))
        result = report.summarize_group({"one": pairs}, True, 8)
        wall = result["slow_tail_minus_typical_ms"]["after"]
        self.assertEqual(wall["main_ms"], 0)
        self.assertGreater(wall["spawn_to_birth_ms"], 0)
        self.assertGreater(wall["exit_to_observer_ms"], 0)
        child = result["slow_lifetime_tail_minus_typical_ms"]["after"]
        self.assertEqual(child["main_ms"], 40)
        self.assertEqual(child["lifetime_ms"],
                         child["birth_to_main_ms"] + child["main_ms"] + child["teardown_ms"])

    def test_difference_of_percentiles_preserves_pairing(self):
        pairs = [({"wall_ms": v}, {"wall_ms": 19 - v}) for v in range(20)]
        stats = report.summarize_group({"one": pairs, "two": pairs}, False, 80)["metrics"]["wall_ms"]
        self.assertEqual(stats["p95_difference"], 0)
        self.assertEqual(stats["by_round"], {"one": 0, "two": 0})
        self.assertLess(stats["p95_difference_ci95"][0], 0)
        self.assertGreater(stats["p95_difference_ci95"][1], 0)

    def test_longest_main_keeps_its_matched_launch_and_bounds_off_cpu_time(self):
        def row(round_number, pair, main, cpu, **counters):
            return dict(round=round_number, condition="busy", pair=pair,
                        pre_main_ms=10, main_ms=main, teardown_ms=1,
                        spawn_to_birth_ms=1, exit_to_observer_ms=0, wall_ms=main + 11,
                        cpu_ms=cpu, **counters)
        rounds = {
            "0/busy": [(row(0, 2, 70, 6), row(0, 2, 3, 8, exit_bytes_read=0))],
            "1/busy": [(row(1, 0, 1, 3), row(1, 0, 2, 5)),
                       (row(1, 2, 18, 12, exit_pageins=4), row(1, 2, 1400, 36, exit_bytes_read=4096))],
        }
        result = report.summarize_group(rounds, True, 8)["longest_main_pair"]
        self.assertEqual(result["before"]["round"], 0)
        self.assertEqual(result["before"]["condition"], "busy")
        self.assertEqual(result["before"]["pair"], 2)
        self.assertEqual(result["before"]["after"], {
            "main_ms": 3, "process_cpu_ms": 8, "main_off_cpu_lower_bound_ms": 0, "exit_bytes_read": 0})
        self.assertEqual(result["after"], {
            "round": 1, "condition": "busy", "pair": 2,
            "before": {"main_ms": 18, "process_cpu_ms": 12, "main_off_cpu_lower_bound_ms": 6,
                       "exit_pageins": 4},
            "after": {"main_ms": 1400, "process_cpu_ms": 36, "main_off_cpu_lower_bound_ms": 1364,
                      "exit_bytes_read": 4096},
        })

    def test_zero_read_comparison_keeps_both_sides_of_the_same_pair(self):
        def row(wall, reads):
            return dict(wall_ms=wall, exit_bytes_read=reads)
        cases = [(row(100, 1), row(2, 0)), (row(3, 0), row(90, 2)), (row(4, 0), row(7, 0))]
        result = report.summarize_group({"one": cases}, False, 8)
        self.assertEqual(result["metrics"]["wall_ms"]["before"]["p95"], 100)
        self.assertEqual(result["metrics"]["wall_ms"]["after"]["p95"], 90)
        self.assertEqual(result["exit_reads"],
                         {"before_nonzero": 1, "after_nonzero": 1, "both_zero_pairs": 1,
                          "both_zero_wall_p95_ms": {"before": 4, "after": 7}})
        none = report.summarize_group({"one": cases[:2]}, False, 8)["exit_reads"]
        self.assertEqual(none["both_zero_pairs"], 0)
        self.assertNotIn("both_zero_wall_p95_ms", none)


@unittest.skipUnless(sys.platform == "darwin", "macOS process lifetime counters required")
class WarmLaunchBoundaries(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.root = Path(cls.tmp.name)
        source = BENCH / "macos-warm-launch.c"
        helper, entry = cls.root / "clock.dylib", cls.root / "entry.o"
        cc = ["xcrun", "clang", "-O2", "-Wall", "-Wextra", "-Werror"]
        premain = BENCH / "macos-premain.c"
        subprocess.run([*cc, "-dynamiclib", source, premain, "-o", helper], check=True)
        subprocess.run([*cc, "-DNEVERD_WARM_ENTRY", "-c", source, "-o", entry], check=True)
        fixture = cls.root / "delay.c"
        fixture.write_text("""
#include <fcntl.h>
#include <stdint.h>
#include <time.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static void delay(const char *name) {
  const char *phase = getenv("TEST_LAUNCH_PHASE");
  if (phase && strcmp(phase, name) == 0) usleep(35000);
}
static void read_fixture(const char *phase) {
  const char *name = getenv(phase);
  if (name) {
    char byte;
    int fd = open(name, O_RDONLY);
    if (fd < 0 || pread(fd, &byte, 1, 0) != 1 || close(fd)) abort();
  }
}
static void *worker(void *arg) { return arg; }
__attribute__((constructor)) static void initialize(void) {
  read_fixture("READ_BEFORE_MAIN");
  delay("pre");
  const char *phase = getenv("TEST_LAUNCH_PHASE");
  if (phase && strcmp(phase, "joined") == 0) {
    pthread_t thread;
    if (pthread_create(&thread, NULL, worker, NULL) || pthread_join(thread, NULL))
      abort();
  }
  if (phase && strcmp(phase, "cpu") == 0) {
    uint64_t start = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
    while (clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID) - start < 25000000) {}
  }
}
__attribute__((destructor)) static void finish(void) { delay("teardown"); }
int main(void) { read_fixture("READ_IN_MAIN"); delay("main"); return 0; }
""")
        cls.exe = cls.root / "fixture"
        subprocess.run([*cc, fixture, entry, "-Wl,-e,_neverd_warm_entry", "-o", cls.exe], check=True)
        subprocess.run([*cc, "-DNEVERD_PREMAIN_ENTRY", "-c", premain, "-o", entry], check=True)
        cls.accounted = cls.root / "accounted"
        subprocess.run([*cc, fixture, entry, "-Wl,-e,_neverd_premain_entry", "-o", cls.accounted],
                       check=True)
        cls.clock = launch.Clock(helper)

    def test_delays_are_charged_to_their_own_phase(self):
        for phase, field in [("pre", "pre_main_ms"), ("main", "main_ms"), ("teardown", "teardown_ms")]:
            with self.subTest(phase=phase):
                env = {**os.environ, "TEST_LAUNCH_PHASE": phase}
                row = launch.observe(self.clock, [str(self.exe)], env, True, self.root / "stderr")
                self.assertGreaterEqual(row[field], 30)
                parts = sum(row[k] for k in ("pre_main_ms", "main_ms", "teardown_ms", "exit_to_observer_ms"))
                self.assertTrue(math.isclose(parts, row["wall_ms"]))

    def test_entry_distinguishes_constructor_cpu_from_sleep(self):
        for phase, field, minimum in (("cpu", "cpu_ms", 24), ("pre", "other_ms", 30)):
            with self.subTest(phase=phase):
                row = launch.observe(self.clock, [str(self.accounted)],
                                     dict(os.environ, TEST_LAUNCH_PHASE=phase),
                                     True, self.root / "stderr", entry_counters=True)
                lower, upper = report.entry_bounds(row)[field]
                gate = row["probe_to_gate_ms"] + row["gate_to_observer_ms"]
                self.assertGreaterEqual(upper, minimum)
                self.assertGreaterEqual(lower + gate, minimum)

    def test_entry_bounds_cover_a_sleep_offset_that_grows_during_launch(self):
        initial = 1 << 44
        final = initial + (1 << 32)
        offsets = iter((initial, final))

        def continuous_ticks():
            return self.clock.lib.warm_clock() + next(offsets)

        with mock.patch.object(self.clock, "continuous_ticks", continuous_ticks):
            row = launch.observe(self.clock, [str(self.accounted)], os.environ, True,
                                 self.root / "stderr", entry_counters=True)
        lower, upper = row["continuous_minus_absolute_ticks"]
        self.assertGreater(lower, 0)
        self.assertLessEqual(lower, initial)
        self.assertGreaterEqual(upper, final)

    def test_file_observer_stops_before_main_and_leaves_control_pages_cold(self):
        with tempfile.TemporaryDirectory(dir=self.root) as tmp:
            root = Path(tmp)
            source = root / "source"
            source.write_bytes(os.urandom(4 * os.sysconf("SC_PAGE_SIZE")))
            files = {k: root / k for k in ("early", "late", "control")}
            for path in files.values():
                subprocess.run(["cp", "-c", source, path], check=True)
            env = dict(os.environ, READ_BEFORE_MAIN=str(files["early"]), READ_IN_MAIN=str(files["late"]))
            row = launch.observe(self.clock, [str(self.accounted)], env, True, root / "stderr",
                                 entry_counters=True, entry_files=files.items())
            self.assertLess(row["birth_ticks"], row["entry_ticks"])
            self.assertGreater(row["pid"], 0)
            self.assertGreaterEqual(row["exit_bytes_read"], row["bytes_read"])
            self.assertGreaterEqual(row["exit_pageins"], row["pageins"])
            self.assertEqual(row["page_size"], os.sysconf("SC_PAGE_SIZE"))
            summary = report.entry_tail([row])["file_pages"]["slowest_mean"]
            for name, stats in row["file_pages"].items():
                self.assertEqual(summary[name]["became_resident"], stats["became_resident"])
                self.assertEqual(stats["inode"], files[name].stat().st_ino)
                self.assertEqual(stats["resident_before"], 0)
                self.assertLessEqual(stats["before_ticks"][1], row["birth_ticks"])
                self.assertGreaterEqual(stats["at_entry_ticks"][0], row["entry_ticks"])
                if name == "early":
                    self.assertGreater(stats["became_resident"], 0)
                else:
                    self.assertEqual(stats["became_resident"], 0)

    def test_watching_two_names_for_one_file_rejects_the_sample(self):
        path = self.root / "alias"
        os.link(self.exe, path)
        with self.assertRaisesRegex(ValueError, "distinct"):
            launch.observe(self.clock, [str(self.accounted)], os.environ, True, self.root / "stderr",
                           entry_counters=True, entry_files=[("a", self.exe), ("b", path)])

    def test_joined_initializer_thread_prevents_wall_partition(self):
        with self.assertRaisesRegex(ValueError, "initializer threads"):
            launch.observe(self.clock, [str(self.accounted)], dict(os.environ, TEST_LAUNCH_PHASE="joined"),
                           True, self.root / "stderr", entry_counters=True)

    def test_pause_after_entry_is_outside_main(self):
        original_snapshot = launch.snapshot
        def delayed_snapshot(clock, pid):
            counters = original_snapshot(clock, pid)
            time.sleep(.04)
            return counters
        with mock.patch.object(launch, "snapshot", side_effect=delayed_snapshot):
            row = launch.observe(self.clock, [str(self.accounted)],
                                 dict(os.environ, TEST_LAUNCH_PHASE="main"),
                                 True, self.root / "stderr", entry_counters=True)
        self.assertGreaterEqual(row["observed_pause_ms"], 35)
        self.assertGreaterEqual(row["main_ms"], 30)
        self.assertNotIn("wall_ms", row)

    def test_exit_before_stop_reaps_the_child(self):
        original_spawn = os.posix_spawn
        children = []
        def spawn(*args, **kwargs):
            children.append(original_spawn(*args, **kwargs))
            return children[-1]
        with mock.patch.object(launch.os, "posix_spawn", side_effect=spawn):
            with self.assertRaises(OSError):
                launch.observe(self.clock, ["/usr/bin/true"], os.environ, True,
                               self.root / "stderr", entry_counters=True)
        with self.assertRaises(ChildProcessError):
            os.waitpid(children[0], os.WNOHANG)

    def test_reaper_delay_is_outside_kernel_lifetime(self):
        original_select = launch.select.select
        def delay_after_exit(*args):
            result = original_select(*args)
            time.sleep(.035)
            return result
        with mock.patch.object(launch.select, "select", side_effect=delay_after_exit):
            row = launch.observe(self.clock, ["/usr/bin/true"], os.environ, False, self.root / "stderr")
        self.assertGreaterEqual(row["exit_to_observer_ms"], 30)
        self.assertTrue(math.isclose(row["spawn_to_birth_ms"] + row["lifetime_ms"] +
                                     row["exit_to_observer_ms"], row["wall_ms"]))


if __name__ == "__main__":
    unittest.main()
