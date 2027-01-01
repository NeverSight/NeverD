"""The optional source intake never executes, trusts or overwrites a download."""
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch
import unittest

from scripts.fixtures import fetch_open_function_sources as fetch


class IntakeTests(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.cache = Path(tmp.name) / "src"
        self.dest = self.cache / "example/lib/include/test.h"
        self.data = b"/* test header */\n"
        self.pin = dict(revision="1"*40, files={"include/test.h": fetch.digest(self.data)})
        self.ledger = {"example/lib": self.pin}

    @patch.object(fetch.subprocess, "run")
    def test_only_a_pinned_source_is_written_and_cache_replay_is_offline(self, run):
        run.return_value.stdout = self.data
        self.assertEqual(fetch.populate(self.cache, self.ledger), 1)
        command, = run.call_args.args
        self.assertEqual(command[-1], "https://raw.githubusercontent.com/example/lib/" + "1"*40 + "/include/test.h")
        self.assertEqual(self.dest.read_bytes(), self.data)
        self.assertEqual(fetch.populate(self.cache, self.ledger), 0)
        self.dest.write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "cache"):
            fetch.populate(self.cache, self.ledger)
        self.assertEqual(self.dest.read_bytes(), b"changed")
        run.assert_called_once()

    @patch.object(fetch.subprocess, "run")
    def test_invalid_file_is_not_cached(self, run):
        run.return_value.stdout = b"not the pinned content"
        with self.assertRaisesRegex(ValueError, "download"):
            fetch.populate(self.cache, self.ledger)
        self.assertFalse(self.dest.exists())

    @patch.object(fetch.subprocess, "run")
    def test_bad_pin_path_or_symlink_never_triggers_network(self, run):
        for record in (dict(self.pin, revision="main"),
                       dict(self.pin, files={"../elsewhere": "f"*64}),
                       dict(self.pin, files={"/absolute": "f"*64})):
            with self.assertRaises(ValueError):
                fetch.populate(self.cache, {"example/lib": record})
        self.cache.mkdir(exist_ok=True)
        (self.cache / "example").symlink_to(self.cache.parent, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "outside"):
            fetch.populate(self.cache, self.ledger)
        run.assert_not_called()
