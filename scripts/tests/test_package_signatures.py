#!/usr/bin/env python3
"""Package a small signature fixture as neverd-<version>-signatures.tar.xz."""

from pathlib import Path
import hashlib
import subprocess
import sys
import tarfile
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / "package_signatures.py"


class PackageSignatures(unittest.TestCase):
    def test_archive_contains_runtime_trees_and_checksum(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "signatures"
            for name in ("elf", "macho", "pe", "features", "linux-kernel"):
                (source / name).mkdir(parents=True)
                (source / name / "marker").write_text(name)
            (source / "README.md").write_text("readme")
            (source / ".git").write_text("no")
            output = root / "dist"
            output.mkdir()
            subprocess.run([sys.executable, SCRIPT, "--source", source,
                            "--version", "1.2.3", "--output", output],
                           check=True, stdout=subprocess.PIPE)
            archive = output / "neverd-1.2.3-signatures.tar.xz"
            self.assertTrue(archive.is_file())
            with tarfile.open(archive) as tar:
                names = set(tar.getnames())
            self.assertIn("signature/pe/marker", names)
            self.assertIn("signature/features/marker", names)
            self.assertFalse(any(name.endswith(".git") for name in names))
            digest = hashlib.sha256(archive.read_bytes()).hexdigest()
            self.assertIn(f"{digest}  {archive.name}",
                          (output / "SHA256SUMS").read_text())


if __name__ == "__main__":
    unittest.main()
