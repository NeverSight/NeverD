from pathlib import Path
import json
import os
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

BENCH = Path(__file__).resolve().parents[1] / "sigprof"
with mock.patch.object(sys, "path", [str(BENCH), *sys.path]):
    import macos_join as join
    import macos_warm_report as report


class JoinTiming(unittest.TestCase):
    def setUp(self):
        self.fields = [1, 1, 1, 100, 102, 10, 340, 1, 20, 300, 1000, 4000, 1,
                       1, 105, 1, 110, 115, 1]

    def decode(self):
        return join.decode(join.PACKET.pack(*self.fields), .001)

    def test_matched_wait_bounds_wakeup_and_initial_thread_cpu(self):
        row = self.decode()
        self.assertEqual(row["status"], "matched_wake")
        self.assertEqual(row["wake_to_wait_return_ms"], [.185, .19])
        self.assertAlmostEqual(row["post_wake_off_cpu_lower_ms"], .180999)
        self.assertAlmostEqual(row["return_to_wake_start_ms"], .01)
        self.assertAlmostEqual(row["wait_return_to_join_ms"], .04)
        self.fields[17] = 350
        self.assertEqual(self.decode()["wake_to_wait_return_ms"], [0, .19])
        self.assertEqual(self.decode()["post_wake_off_cpu_lower_ms"], 0)

    def test_repeated_unblocked_or_unsuccessful_wake_retains_total_only(self):
        for index, value in [(7, 2), (13, 0), (12, 0), (15, 0), (18, 0), (14, 5)]:
            with self.subTest(index=index):
                original = self.fields[index]
                self.fields[index] = value
                row = self.decode()
                self.assertEqual(row["status"], "wake_unresolved")
                self.assertAlmostEqual(row["return_to_join_ms"], .24)
                self.assertNotIn("post_wake_off_cpu_lower_ms", row)
                self.fields[index] = original

    def test_unavailable_launches_remain_in_the_summary(self):
        measured = self.decode()
        self.fields[1] = 2
        missing = self.decode()
        self.assertEqual(missing["status"], "no_unique_join")
        summary = join.summarize([{"worker_join": measured}, {"worker_join": missing}])
        self.assertEqual((summary["launches"], summary["observed_joins"], summary["matched_wakes"]), (2, 1, 1))
        self.assertEqual(summary["matched_means_ms"]["return_to_terminate_hook_ms"], .002)
        self.fields[0] = 0
        with self.assertRaises(ValueError):
            self.decode()

    def test_report_rejects_missing_marked_or_unexpected_stock_join(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "measurements"
            setup = {"event": "setup", "join_probe_sha256": "probe", "rounds": 1, "pairs": 1}
            load = {"event": "load", "round": 0, "condition": "ambient"}
            sample = {"event": "sample", "round": 0, "condition": "ambient", "other": "B", "pair": 0, "side": "A"}
            for row in [dict(sample, kind="marked"), dict(sample, kind="stock", worker_join=self.decode())]:
                with self.subTest(kind=row["kind"]):
                    path.write_text("\n".join(json.dumps(item) for item in (setup, load, row)))
                    with self.assertRaisesRegex(ValueError, "worker join record"):
                        report.summarize(path)

    @unittest.skipUnless(sys.platform == "darwin", "Darwin pthread probe")
    def test_native_worker_destructor_and_join_after_exit(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            fixture = root / "thread.c"
            fixture.write_text("""
#include <libproc.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/proc_info.h>
#include <time.h>
#include <unistd.h>

static pthread_key_t key;
static _Atomic int cleaned;
static void cleanup(void *value) {
  (void)value;
  struct timespec pause = {0, 5000000};
  nanosleep(&pause, NULL);
  cleaned = 1;
}
static void *run(void *unused) {
  pthread_setspecific(key, (void *)1);
  return unused;
}
int main(int argc, char **argv) {
  (void)argv;
  pthread_t thread;
  if (pthread_key_create(&key, cleanup) || pthread_create(&thread, NULL, run, NULL))
    return 1;
  if (argc > 1) {
    struct proc_taskinfo info;
    do {
      usleep(500);
      if (proc_pidinfo(getpid(), PROC_PIDTASKINFO, 0, &info, sizeof(info)) != sizeof(info))
        return 2;
    } while (info.pti_threadnum != 1);
  }
  return pthread_join(thread, NULL) || !cleaned;
}
""")
            exe = root / "thread"
            subprocess.run(["xcrun", "clang", "-O2", fixture, "-o", exe], check=True)
            lib = join.build_library(root, exe)
            record = root / "record"
            for options in ([], ["late"]):
                record.write_bytes(bytes(join.PACKET.size))
                env = {**os.environ, "DYLD_INSERT_LIBRARIES": str(lib), "NEVERD_BENCH_JOIN_RECORD": str(record)}
                subprocess.run([exe, *options], env=env, check=True, timeout=30)
                # The main thread joined exactly this worker. The destructor
                # runs after the start routine returns, before its terminate hook.
                fields = join.PACKET.unpack(record.read_bytes())
                self.assertEqual(fields[:3], (1, 1, 1))
                self.assertLess(fields[3], fields[4])
                self.assertLessEqual(fields[4], fields[6])
                if options:
                    self.assertEqual(join.decode(record.read_bytes(), 1)["status"], "wake_unresolved")
