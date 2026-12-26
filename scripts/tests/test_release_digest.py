"""Regression tests for the shared release artifact digest."""
from __future__ import annotations

import hashlib
from pathlib import Path
import tempfile
import unittest

from scripts import generate_update_manifest, package_cli, package_signatures
from scripts.release_digest import sha256_file


class ReleaseDigestTests(unittest.TestCase):
    def test_all_release_tools_share_digest(self):
        for tool in (generate_update_manifest, package_cli, package_signatures):
            with self.subTest(tool=tool.__name__):
                self.assertIs(tool.sha256_file, sha256_file)

    def test_empty_partial_and_multiple_chunks(self):
        chunk = 1024 * 1024
        fixture = bytes(range(256)) * (2 * chunk // 256 + 1)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "artifact.bin"
            for size in (0, 1, chunk - 1, chunk, chunk + 1, 2 * chunk + 17):
                with self.subTest(size=size):
                    content = fixture[:size]
                    path.write_bytes(content)
                    self.assertEqual(sha256_file(path), hashlib.sha256(content).hexdigest())
            with self.assertRaises(FileNotFoundError):
                sha256_file(path.with_name("missing.bin"))


if __name__ == "__main__":
    unittest.main()
