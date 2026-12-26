"""Unit tests for scripts/generate_update_manifest.py."""
from __future__ import annotations

import json
import os
from pathlib import Path
import tempfile
import unittest

from scripts import generate_update_manifest as gen


class GenerateUpdateManifestTests(unittest.TestCase):
    def test_release_id_strips_v(self):
        self.assertEqual(gen.release_id_from_tag("v3389.0.1"), "3389.0.1")
        self.assertEqual(gen.release_id_from_tag("3389.0.1-nightly.20261224"),
                         "3389.0.1-nightly.20261224")

    def test_stable_manifest_records_pkg_digest(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            pkg = root / "NeverD-3389.0.1-macos.pkg"
            pkg.write_bytes(b"pkg-bytes")
            output = root / "update-manifest.json"
            status = gen.main([
                "--channel", "stable",
                "--tag", "v3389.0.1",
                "--commit", "abc123",
                "--notes", "Stable notes",
                "--base-url", "https://example.test/download",
                "--asset", f"{pkg}:MacOSSignedPkg",
                "--output", str(output),
            ])
            self.assertEqual(status, 0)
            manifest = json.loads(output.read_text(encoding="utf-8"))
            self.assertEqual(manifest["release_id"], "3389.0.1")
            self.assertEqual(manifest["channel"], "stable")
            self.assertEqual(manifest["assets"][0]["name"], pkg.name)
            self.assertEqual(manifest["assets"][0]["install_modes"],
                             ["MacOSSignedPkg"])
            self.assertEqual(manifest["assets"][0]["sha256"],
                             gen.sha256_file(pkg))
            self.assertEqual(manifest["assets"][0]["size"], 9)

    def test_nightly_channel_rejects_stable_tag(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "update-manifest.json"
            status = gen.main([
                "--channel", "nightly",
                "--tag", "v3389.0.1",
                "--output", str(output),
            ])
            self.assertEqual(status, 1)
            self.assertFalse(output.exists())

    def test_absolute_path_resolves_with_or_without_explicit_modes(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "NeverD.zip"
            path.write_bytes(b"payload")
            expected = gen.parse_asset(str(path), "")
            self.assertEqual(expected["install_modes"], ["WindowsPortableZip"])
            self.assertEqual(gen.parse_asset(f"{path}:WindowsPortableZip", ""), expected)
            with self.assertRaisesRegex(ValueError, "unknown install mode"):
                gen.parse_asset(f"{path}:NotAMode", "")

    @unittest.skipIf(os.name == "nt", "colon in filename requires a POSIX filesystem")
    def test_colon_in_existing_asset_path_is_not_a_mode_separator(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "distribution:build.zip"
            path.write_bytes(b"payload")
            expected = gen.parse_asset(str(path), "")
            self.assertEqual(expected["name"], path.name)
            self.assertEqual(expected["install_modes"], ["WindowsPortableZip"])
            self.assertEqual(gen.parse_asset(f"{path}:WindowsPortableZip", ""), expected)
            with self.assertRaisesRegex(ValueError, "unknown install mode"):
                gen.parse_asset(f"{path}:NotAMode", "")

    def test_infer_pkg_mode(self):
        self.assertEqual(gen.infer_modes("NeverD.pkg"), ["MacOSSignedPkg"])
        self.assertEqual(gen.infer_modes("NeverD.deb"), ["LinuxDeb"])

    def test_infer_modes_skips_signature_archives(self):
        self.assertEqual(
            gen.infer_modes("neverd-3389.0.1-signatures.tar.xz"), [])
        self.assertEqual(
            gen.infer_modes("NeverD-SIGNATURES.TAR.XZ"), [])
        self.assertEqual(
            gen.infer_modes("neverd-linux-x86_64.tar.xz"),
            ["LinuxPortableTar"])

    def test_infer_modes_distinguishes_cli_archives(self):
        self.assertEqual(
            gen.infer_modes("neverd-3389.0.1-cli-linux-x86_64.tar.xz"),
            ["LinuxCliTar"])
        self.assertEqual(
            gen.infer_modes("neverd-3389.0.1-cli-linux-arm64.tar.xz"),
            ["LinuxCliTar"])
        self.assertEqual(
            gen.infer_modes("neverd-3389.0.1-cli-macos-arm64.tar.xz"),
            ["MacOSCliTar"])
        self.assertEqual(
            gen.infer_modes("neverd-3389.0.1-cli-windows-x64.zip"),
            ["WindowsCliZip"])
        self.assertEqual(
            gen.infer_modes("neverd-3389.0.1-cli-windows-arm64.zip"),
            ["WindowsCliZip"])
        self.assertEqual(
            gen.infer_modes("neverd-3389.0.1-linux-x86_64.tar.xz"),
            ["LinuxPortableTar"])
        self.assertEqual(
            gen.infer_modes("neverd-3389.0.1-macos-arm64.tar.xz"),
            ["MacOSPortableTar"])
        self.assertEqual(
            gen.infer_modes("neverd-3389.0.1-windows-x64.zip"),
            ["WindowsPortableZip"])


if __name__ == "__main__":
    unittest.main()
