#!/usr/bin/env python3
"""Unit tests for scripts/package_cli.py."""

from __future__ import annotations

import tarfile
import tempfile
import unittest
from unittest import mock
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
            self.assertNotIn("neverd-3389.0.1-cli-linux-x86_64/bin/neverd-harness", names)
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

    def test_staging_keeps_payload_and_filters_without_unused_source_probes(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            prefix = root / "stage"
            bin_dir = prefix / "bin"
            bin_dir.mkdir(parents=True)
            for name in ("neverd.exe", "libsample.dll", "libsample.so",
                         "libsample.dylib", "QtCore.dll", "unrelated.txt"):
                (bin_dir / name).write_bytes(b"ordinary fixture")
            for name in ("sdk", "licenses", "plugins"):
                (bin_dir / name).mkdir()
                (bin_dir / name / "marker").write_text(name)
            payload = root / "payload"
            payload.mkdir()
            with mock.patch.object(pack, "magic", wraps=pack.magic) as probe:
                pack.stage_payload(prefix, payload, "windows-x64")
            files = {p.relative_to(payload / "bin").as_posix()
                     for p in (payload / "bin").rglob("*") if p.is_file()}
            self.assertEqual(files, {"neverd.exe", "libsample.dll", "libsample.so",
                                     "libsample.dylib", "sdk/marker", "licenses/marker"})
            for call in probe.call_args_list:
                self.assertNotEqual(call.args[0].parent, bin_dir)

    def test_all_cli_targets_exclude_harness_and_qt_network(self):
        excluded = ("neverd-harness", "neverd-harness.exe", "ndh", "ndh.exe",
                    "ndh.cmd", "QtNetwork.framework", "QtNetwork",
                    "libQt6Network.so", "Qt6Network.dll")
        for platform_id in ("linux-x86_64", "linux-arm64", "macos-arm64",
                            "windows-x64", "windows-arm64"):
            with self.subTest(platform_id=platform_id), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                source = root / "stage" / "bin"
                source.mkdir(parents=True)
                cli = "neverd.exe" if platform_id.startswith("windows-") else "neverd"
                write_exe(source / cli)
                for name in excluded:
                    if name.endswith(".framework"):
                        (source / name).mkdir()
                    else:
                        write_exe(source / name)
                write_exe(source / "nd")
                write_exe(source / "nd.cmd")
                payload = root / "payload"
                payload.mkdir()
                pack.stage_payload(source.parent, payload, platform_id)
                names = {path.name for path in (payload / "bin").iterdir()}
                self.assertTrue({cli, "nd", "nd.cmd"} <= names)
                self.assertFalse(names.intersection(excluded), names)
                # Verify package contents without executing a foreign-target fixture.
                with mock.patch.object(pack.os, "access", return_value=False):
                    pack.verify_standalone(payload, platform_id)

    def test_verify_rejects_harness_aliases_and_qt_network(self):
        with tempfile.TemporaryDirectory() as directory:
            payload = Path(directory) / "payload"
            binary = payload / "bin" / "neverd"
            write_exe(binary)
            for name in ("neverd-harness", "neverd-harness.exe", "ndh", "ndh.exe",
                         "ndh.cmd", "QtNetwork", "QtNetwork.framework"):
                with self.subTest(name=name):
                    path = binary.parent / name
                    write_exe(path)
                    with self.assertRaises(SystemExit):
                        pack.verify_standalone(payload, "linux-x86_64")
                    path.unlink()

    def test_verify_rejects_macos_qt_network_dependency(self):
        with tempfile.TemporaryDirectory() as directory:
            payload = Path(directory) / "payload"
            write_exe(payload / "bin" / "neverd")
            with mock.patch.object(pack, "is_macho", return_value=True), \
                    mock.patch.object(pack, "macho_dependencies", return_value=[
                        "@rpath/QtNetwork.framework/Versions/A/QtNetwork"]):
                with self.assertRaisesRegex(SystemExit, "still links Qt"):
                    pack.verify_standalone(payload, "macos-arm64")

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
