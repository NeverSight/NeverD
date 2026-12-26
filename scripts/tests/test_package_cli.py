#!/usr/bin/env python3
"""Unit tests for scripts/package_cli.py."""

from __future__ import annotations

import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path

from scripts import package_cli as pack


def write_exe(path: Path, body: bytes = b"#!/bin/sh\necho neverd\n") -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(body)
    path.chmod(0o755)


class PackageCliTests(unittest.TestCase):
    def make_tree(self, root: Path) -> Path:
        prefix = root / "stage"
        write_exe(prefix / "bin" / "neverd")
        write_exe(prefix / "bin" / "neverd-harness")
        write_exe(prefix / "bin" / "neverd-gui")
        write_exe(prefix / "bin" / "neverd-harness-gui")
        (prefix / "bin" / "libneverd.dylib").write_bytes(b"engine")
        (prefix / "bin" / "QtCore.framework").mkdir(parents=True)
        (prefix / "bin" / "signature").mkdir()
        (prefix / "bin" / "signature" / "elf").mkdir()
        (prefix / "NeverD.app" / "Contents" / "MacOS").mkdir(parents=True)
        (prefix / "LICENSE").write_text("license\n", encoding="utf-8")
        (prefix / "README.md").write_text("readme\n", encoding="utf-8")
        return prefix

    def test_archive_names_match_cli_convention(self):
        self.assertEqual(
            pack.archive_name("3389.0.1", "linux-x86_64"),
            "neverd-3389.0.1-cli-linux-x86_64.tar.xz")
        self.assertEqual(
            pack.archive_name("3389.0.1-nightly.20261225", "macos-arm64"),
            "neverd-3389.0.1-nightly.20261225-cli-macos-arm64.tar.xz")
        self.assertEqual(
            pack.archive_name("3389.0.1", "windows-x64"),
            "neverd-3389.0.1-cli-windows-x64.zip")

    def test_packages_cli_tools_and_excludes_gui_qt_and_signatures(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            prefix = self.make_tree(root)
            output = root / "dist"
            output.mkdir()
            archive = pack.package_cli(
                source=prefix, release_id="3389.0.1", output=output,
                platform_id="linux-x86_64", verify=False)
            self.assertEqual(archive.name, "neverd-3389.0.1-cli-linux-x86_64.tar.xz")
            with tarfile.open(archive) as tar:
                names = set(tar.getnames())
            self.assertIn("neverd-3389.0.1-cli-linux-x86_64/bin/neverd", names)
            self.assertIn("neverd-3389.0.1-cli-linux-x86_64/bin/neverd-harness", names)
            self.assertIn("neverd-3389.0.1-cli-linux-x86_64/LICENSE", names)
            self.assertFalse(any("neverd-gui" in name for name in names))
            self.assertFalse(any("NeverD.app" in name for name in names))
            self.assertFalse(any("signature" in name.split("/") for name in names))
            self.assertFalse(any("QtCore" in name for name in names))
            digest = pack.sha256_file(archive)
            self.assertIn(f"{digest}  {archive.name}",
                          (output / "SHA256SUMS").read_text(encoding="utf-8"))

    def test_windows_zip_uses_single_toplevel_directory(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            prefix = root / "win"
            write_exe(prefix / "bin" / "neverd.exe", b"MZ")
            write_exe(prefix / "bin" / "neverd-gui.exe", b"MZ")
            output = root / "dist"
            output.mkdir()
            archive = pack.package_cli(
                source=prefix, release_id="3389.0.1", output=output,
                platform_id="windows-arm64", verify=False)
            with zipfile.ZipFile(archive) as zipped:
                names = zipped.namelist()
            self.assertTrue(all(name.startswith("neverd-3389.0.1-cli-windows-arm64/")
                                for name in names))
            self.assertIn("neverd-3389.0.1-cli-windows-arm64/bin/neverd.exe", names)
            self.assertFalse(any(name.endswith("neverd-gui.exe") for name in names))

    def test_find_prefix_accepts_build_bin_and_install_trees(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            prefix = self.make_tree(root)
            self.assertEqual(pack.find_prefix(prefix), prefix.resolve())
            self.assertEqual(pack.find_prefix(prefix / "bin"), prefix.resolve())

    def test_verify_rejects_missing_cli_and_bundled_signatures(self):
        with tempfile.TemporaryDirectory() as directory:
            payload = Path(directory) / "payload"
            (payload / "bin").mkdir(parents=True)
            with self.assertRaises(SystemExit):
                pack.verify_standalone(payload, "linux-x86_64")
            write_exe(payload / "bin" / "neverd")
            (payload / "signature").mkdir()
            with self.assertRaises(SystemExit):
                pack.verify_standalone(payload, "linux-x86_64")


if __name__ == "__main__":
    unittest.main()
