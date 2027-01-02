"""Unit tests for scripts/generate_update_manifest.py."""
from __future__ import annotations

from contextlib import redirect_stderr
import io
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock
import zipfile

from scripts import generate_update_manifest as gen


def write_windows_zip(path: Path, prefix: str = "") -> None:
    with zipfile.ZipFile(path, "w") as archive:
        archive.writestr(prefix + "bin/neverd.exe", b"payload")


class GenerateUpdateManifestTests(unittest.TestCase):
    def test_release_id_strips_v(self):
        self.assertEqual(gen.release_id_from_tag("v3389.0.1"), "3389.0.1")
        self.assertEqual(gen.release_id_from_tag("3389.0.1-nightly.20261224"),
                         "3389.0.1-nightly.20261224")

    def test_tag_whitespace_preserves_consistent_release_identity(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "manifest.json"
            for tag, expected in ((" v1.2.3 ", "v1.2.3"),
                                  (" 1.2.3 ", "v1.2.3"),
                                  (" V1.2.3\n", "V1.2.3")):
                with self.subTest(tag=tag):
                    status = gen.main(["--channel", "stable", "--tag", tag,
                                       "--output", str(output)])
                    self.assertEqual(status, 0)
                    manifest = json.loads(output.read_text(encoding="utf-8"))
                    self.assertEqual(manifest["release_id"], "1.2.3")
                    self.assertEqual(manifest["tag"], expected)
                    self.assertTrue(manifest["html_url"].endswith("/tag/" + expected))

    def test_explicit_release_url_is_preserved(self):
        manifest = gen.build_manifest(channel="stable", tag=" v1.2.3 ",
                                      commit="", notes="", assets=[],
                                      html_url="https://example.test/release")
        self.assertEqual(manifest["tag"], "v1.2.3")
        self.assertEqual(manifest["html_url"], "https://example.test/release")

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

    def test_notes_and_output_io_errors_are_reported(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            bad_notes = root / "invalid-notes.txt"
            bad_notes.write_bytes(b"\xff")
            output = root / "update-manifest.json"
            for extra, target in (
                (["--notes-file", str(root / "missing.txt")], output),
                (["--notes-file", str(bad_notes)], output),
                ([], root / "missing-parent" / "manifest.json"),
            ):
                with self.subTest(extra=extra, target=target):
                    with redirect_stderr(io.StringIO()) as errors:
                        status = gen.main(["--channel", "stable", "--tag", "v1.2.3",
                                           *extra, "--output", str(target)])
                    self.assertEqual(status, 1)
                    self.assertTrue(errors.getvalue())
                    self.assertFalse(target.exists())

    def test_invalid_channel_tag_rejects_before_reading_assets(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            asset = root / "large.tar.xz"
            asset.write_bytes(b"payload")
            output = root / "update-manifest.json"
            with mock.patch.object(gen, "sha256_file", wraps=gen.sha256_file) as digest:
                with redirect_stderr(io.StringIO()) as errors:
                    status = gen.main(["--channel", "nightly", "--tag", "v1.2.3",
                                       "--asset", str(asset), "--output", str(output)])
                self.assertEqual(status, 1)
                self.assertIn("nightly release_id", errors.getvalue())
                digest.assert_not_called()
            self.assertFalse(output.exists())

    def test_manifest_rejects_wrapped_windows_updates(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            output = root / "update-manifest.json"
            for name in ("neverd-1.2.3-cli-windows-arm64.zip", "neverd-1.2.3-windows-x64.zip"):
                with self.subTest(name=name):
                    path = root / name
                    write_windows_zip(path, path.stem + "/")
                    with redirect_stderr(io.StringIO()) as errors:
                        status = gen.main(["--channel", "stable", "--tag", "v1.2.3",
                                           "--asset", str(path), "--output", str(output)])
                    self.assertEqual(status, 1)
                    self.assertIn("bin/neverd.exe", errors.getvalue())
                    self.assertFalse(output.exists())

    def test_manifest_rejects_empty_windows_executable(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            output = root / "update-manifest.json"
            for name in ("neverd-1.2.3-cli-windows-arm64.zip", "neverd-1.2.3-windows-x64.zip"):
                with self.subTest(name=name):
                    path = root / name
                    with zipfile.ZipFile(path, "w") as archive:
                        archive.writestr("bin/neverd.exe", b"")
                    with redirect_stderr(io.StringIO()) as errors:
                        status = gen.main(["--channel", "stable", "--tag", "v1.2.3",
                                           "--asset", str(path), "--output", str(output)])
                    self.assertEqual(status, 1)
                    self.assertIn("bin/neverd.exe", errors.getvalue())
                    self.assertFalse(output.exists())

    def test_explicit_windows_mode_requires_a_zip(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "update.zip"
            path.write_bytes(b"not a ZIP")
            with self.assertRaisesRegex(ValueError, "ZIP"):
                gen.parse_asset(f"{path}:WindowsCliZip", "")

    def test_absolute_path_resolves_with_or_without_explicit_modes(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "NeverD.zip"
            write_windows_zip(path)
            expected = gen.parse_asset(str(path), "")
            self.assertEqual(expected["install_modes"], ["WindowsPortableZip"])
            self.assertEqual(gen.parse_asset(f"{path}:WindowsPortableZip", ""), expected)
            with self.assertRaisesRegex(ValueError, "unknown install mode"):
                gen.parse_asset(f"{path}:NotAMode", "")

    @unittest.skipIf(os.name == "nt", "colon in filename requires a POSIX filesystem")
    def test_colon_in_existing_asset_path_is_not_a_mode_separator(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "distribution:build.zip"
            write_windows_zip(path)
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


    def test_windows_installers_are_selected_only_for_installed_copies(self):
        import hashlib
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for arch in ("x64", "arm64"):
                for version in ("1.2.3", "1.2.3-nightly.20270101"):
                    installer = root / f"neverd-{version}-windows-{arch}-setup.exe"
                    installer.write_bytes(b"MZ installer")
                    asset = gen.parse_asset(str(installer), "https://example.test")
                    self.assertEqual(asset["install_modes"], ["WindowsInstaller"])
                    self.assertEqual(asset["name"], installer.name)
                    self.assertEqual(asset["size"], len(b"MZ installer"))
                    self.assertEqual(asset["sha256"], hashlib.sha256(b"MZ installer").hexdigest())
                self.assertEqual(gen.infer_modes(f"neverd-1.2.3-windows-{arch}.zip"),
                                 ["WindowsPortableZip"])
            for name in ("other-setup.exe", "neverd-1.2.3-linux-x64-setup.exe",
                         "neverd-cli-1.2.3-windows-x64-setup.exe"):
                self.assertEqual(gen.infer_modes(name), [])


if __name__ == "__main__":
    unittest.main()
