import hashlib
import io
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from archive_capstone_benchmark_reports import archive_reports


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
