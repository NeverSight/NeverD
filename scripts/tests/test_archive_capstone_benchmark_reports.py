import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from archive_capstone_benchmark_reports import archive_reports, report_files, share_identical_reviews


class ReportFilesTest(unittest.TestCase):
    def test_only_regular_files_are_returned(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            nested = root / "nested"
            nested.mkdir()
            files = [root / "first", nested / "second"]
            for path in files:
                path.write_text("fixture")
            self.assertCountEqual(report_files(root), files)
            with self.assertRaisesRegex(ValueError, "unexpected report entry"):
                report_files(root / "missing")

    def test_symlink_is_rejected_without_following_it(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            target = root / "target"
            target.mkdir()
            (target / "text").write_text("fixture")
            link = root / "link"
            try:
                link.symlink_to(target, target_is_directory=True)
            except (OSError, NotImplementedError):
                self.skipTest("symlinks are unavailable")
            with self.assertRaisesRegex(ValueError, "unexpected report entry"):
                report_files(root)
            with self.assertRaisesRegex(ValueError, "unexpected report entry"):
                report_files(link)
            self.assertEqual((target / "text").read_text(), "fixture")
            link.unlink()
            link.symlink_to(target / "missing")
            with self.assertRaisesRegex(ValueError, "unexpected report entry"):
                report_files(root)

    @unittest.skipUnless(hasattr(os, "mkfifo"), "FIFO requires a POSIX filesystem")
    def test_non_regular_file_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            os.mkfifo(root / "fifo")
            with self.assertRaisesRegex(ValueError, "unexpected report entry"):
                report_files(root)


@unittest.skipUnless(shutil.which("zstd"), "zstd is required for benchmark report archives")
class ArchiveReportsTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.source = self.root / "native"
        (self.source / "host").mkdir(parents=True)
        self.expected = {"native/host/time.json": b'{"ns":63}\n', "native/output": bytes(range(256))}
        for name, data in self.expected.items():
            (self.root / name).write_bytes(data)
        (self.root / "decision.json").write_text('{"complete":true}\n')

    @unittest.skipUnless(sys.platform == "darwin", "requires filesystem cloning on macOS")
    def test_equal_reviews_remain_independently_writable(self):
        original = self.root / "decision.json"
        peer = self.root / "native-review.json"
        peer.write_bytes(original.read_bytes())
        different = self.root / "different.json"
        different.write_text('{"complete":null}\n')
        self.assertEqual(different.stat().st_size, original.stat().st_size)
        self.assertEqual(share_identical_reviews(self.root), {peer.name: original.stat().st_size})
        self.assertEqual(share_identical_reviews(self.root), {})
        self.assertNotEqual(peer.stat().st_ino, original.stat().st_ino)
        peer.write_text("independent")
        self.assertEqual(original.read_bytes(), b'{"complete":true}\n')
        self.assertEqual(different.read_bytes(), b'{"complete":null}\n')

    def test_archive_only_the_reviewed_failed_attempt(self):
        (self.root / "decision.json").unlink()
        record = self.root / "native-run.json"
        run = {"id": 9, "head_sha": "abc", "run_attempt": 2, "status": "completed", "conclusion": "failure"}
        (self.root / "failure-assessment.json").write_text(json.dumps({"complete": True, "run": run}))
        for other in [dict(run, run_attempt=1), dict(run, status="in_progress", conclusion=None)]:
            record.write_text(json.dumps(other))
            with self.assertRaisesRegex(ValueError, "has not finished"):
                archive_reports(self.root, "native")
            self.assertTrue((self.source / "output").is_file())
        record.write_text(json.dumps(run))
        receipt = archive_reports(self.root, "native")
        self.assertTrue(receipt["sha256_verified_after_decompression"])
        self.assertFalse(self.source.exists())

    def test_legacy_native_decision_uses_the_reviewed_successful_attempt(self):
        decision = self.root / "decision.json"
        legacy = '{"publish":false}\n'
        decision.write_text(legacy)
        run = {"id": 83, "run_attempt": 2, "status": "completed", "conclusion": "success"}
        (self.root / "native-run.json").write_text(json.dumps(run))
        review = self.root / "native-review.json"
        for previous in (None, dict(run, run_attempt=1)):
            if previous:
                review.write_text(json.dumps({"complete": True, "run": previous}))
            with self.assertRaisesRegex(ValueError, "has not finished"):
                archive_reports(self.root, "native")
            self.assertTrue(self.source.exists())
        review.write_text(json.dumps({"complete": True, "run": run}))
        decision.write_text('{"complete":false}\n')
        with self.assertRaisesRegex(ValueError, "has not finished"):
            archive_reports(self.root, "native")
        decision.write_text(legacy)
        receipt = archive_reports(self.root, "native")
        self.assertTrue(receipt["sha256_verified_after_decompression"])
        self.assertEqual(decision.read_text(), legacy)
        self.assertEqual(archive_reports(self.root, "native"), receipt)

    def test_native_success_without_a_publication_decision(self):
        decision = self.root / "decision.json"
        decision.unlink()
        run = {"id": 84, "run_attempt": 2, "status": "completed", "conclusion": "success"}
        (self.root / "native-run.json").write_text(json.dumps(run))
        review = self.root / "native-review.json"
        for attempt in (dict(run, run_attempt=1), dict(run, status="in_progress")):
            review.write_text(json.dumps({"complete": True, "run": attempt}))
            with self.assertRaisesRegex(ValueError, "has not finished"):
                archive_reports(self.root, "native")
        review.write_text(json.dumps({"complete": True, "run": run}))
        with self.assertRaisesRegex(ValueError, "has not finished"):
            archive_reports(self.root, "product")
        receipt = archive_reports(self.root, "native")
        self.assertTrue(receipt["sha256_verified_after_decompression"])
        self.assertEqual(archive_reports(self.root, "native"), receipt)
        self.assertFalse(decision.exists())

    def test_verified_roundtrip_and_partial_cleanup_retry(self):
        receipt = archive_reports(self.root, "native")
        packed = self.root / "archive" / receipt["archive"]
        self.assertFalse(self.source.exists())

        self.assertEqual(receipt["archive_sha256"], hashlib.sha256(packed.read_bytes()).hexdigest())
        with tarfile.open(fileobj=io.BytesIO(subprocess.check_output(["zstd", "-qdc", packed]))) as archive:
            for name, data in self.expected.items():
                self.assertEqual(archive.extractfile(name).read(), data)
                self.assertEqual(receipt["members"][name], [len(data), hashlib.sha256(data).hexdigest()])
        self.assertEqual(json.loads((self.root / "archive/native-index.json").read_text()), receipt)
        self.source.mkdir()
        (self.source / "output").write_bytes(self.expected["native/output"])
        self.assertEqual(archive_reports(self.root, "native"), receipt)
        self.assertFalse(self.source.exists())

    def test_historical_profile_uses_its_own_run_and_review(self):
        source = self.root / "profile"
        self.source.rename(source)
        run = {"id": 12, "head_sha": "def", "run_attempt": 2, "status": "completed", "conclusion": "success"}
        (self.root / "profile-run.json").write_text(json.dumps(run))
        review_path = self.root / "profile-review.json"
        for previous in (None, dict(run, run_attempt=1)):
            if previous is not None:
                review_path.write_text(json.dumps({"complete": True, "run": previous}))
            with self.assertRaisesRegex(ValueError, "has not finished"):
                archive_reports(self.root, "profile")
            self.assertTrue((source / "output").is_file())
        review_path.write_text(json.dumps({"complete": True, "run": run}))
        receipt = archive_reports(self.root, "profile")
        self.assertTrue(receipt["sha256_verified_after_decompression"])
        self.assertFalse(source.exists())
        self.assertEqual(archive_reports(self.root, "profile"), receipt)

    def test_changed_report_keeps_all_remaining_originals(self):
        archive_reports(self.root, "native")
        (self.source / "host").mkdir(parents=True)
        for name, data in self.expected.items():
            (self.root / name).write_bytes(data)
        (self.source / "output").write_bytes(b"revised")
        with self.assertRaisesRegex(ValueError, "differs"):
            archive_reports(self.root, "native")
        self.assertEqual((self.source / "output").read_bytes(), b"revised")
        self.assertTrue((self.source / "host/time.json").exists())

    def test_non_object_metadata_fails_before_removing_reports(self):
        for contents in ("[]", "null", '"complete"', "true"):
            with self.subTest(contents=contents):
                (self.root / "decision.json").write_text(contents)
                with self.assertRaisesRegex(ValueError, "JSON object"):
                    archive_reports(self.root, "native")
                self.assertTrue((self.source / "output").is_file())
                self.assertFalse((self.root / "archive").exists())

    def test_non_object_review_and_run_are_rejected(self):
        (self.root / "decision.json").unlink()
        record = self.root / "native-run.json"
        review = self.root / "native-review.json"
        run = {"id": 9, "status": "completed", "conclusion": "success"}
        for bad in (record, review):
            with self.subTest(bad=bad.name):
                record.write_text(json.dumps(run))
                review.write_text(json.dumps({"complete": True, "run": run}))
                bad.write_text("[]")
                with self.assertRaisesRegex(ValueError, "JSON object"):
                    archive_reports(self.root, "native")
                self.assertTrue((self.source / "output").is_file())

    def test_invalid_index_preserves_remaining_originals(self):
        archive_reports(self.root, "native")
        self.source.mkdir()
        (self.source / "output").write_bytes(self.expected["native/output"])
        (self.root / "archive/native-index.json").write_text("null")
        with self.assertRaisesRegex(ValueError, "JSON object"):
            archive_reports(self.root, "native")
        self.assertEqual((self.source / "output").read_bytes(), self.expected["native/output"])

    def test_shared_review_rejects_non_object_decision_before_cloning(self):
        (self.root / "decision.json").write_text("[]")
        with self.assertRaisesRegex(ValueError, "JSON object"):
            share_identical_reviews(self.root)
        self.assertFalse((self.root / "archive").exists())

    def test_invalid_decision_has_a_clean_cli_error(self):
        (self.root / "decision.json").write_text("[]")
        script = Path(__file__).resolve().parents[1] / "archive_capstone_benchmark_reports.py"
        completed = subprocess.run([sys.executable, str(script), str(self.root), "native"],
                                   capture_output=True, text=True)
        self.assertEqual(completed.returncode, 1)
        self.assertIn("decision.json: expected a JSON object", completed.stderr)
        self.assertNotIn("Traceback", completed.stderr)
        self.assertTrue((self.source / "output").is_file())

    def test_rejects_unfinished_round_and_unexpected_report_name(self):
        (self.root / "decision.json").write_text('{"complete":false}\n')
        with self.assertRaisesRegex(ValueError, "has not finished"):
            archive_reports(self.root, "native")
        with self.assertRaisesRegex(ValueError, "unknown report directory"):
            archive_reports(self.root, "../")
        self.assertFalse((self.root / "archive").exists())
        self.assertTrue((self.source / "output").is_file())


if __name__ == "__main__":
    unittest.main()
