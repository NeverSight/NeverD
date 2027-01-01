import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock

from scripts import package_cli as pack


MACHO = bytes.fromhex("cffaedfe")


def write(path, content=b"data"):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(content)
    path.chmod(0o755)
    return path


class PackageCliTerminalTests(unittest.TestCase):
    def make_source(self, root, platform):
        prefix = root / "source"
        windows = platform.startswith("windows-")
        suffix = ".exe" if windows else ""
        for name in ("neverd", "neverd-harness-tui", "neverd-harness",
                     "neverd-harness-python", "neverd-gui", "neverd-harness-gui"):
            write(prefix / "bin" / (name + suffix))
        write(prefix / "bin/signature/elf/db", b"signature")
        write(prefix / "share/neverd-harness/licenses/monty/Monty-LICENSE.txt", b"monty license")
        if windows:
            qt = prefix / "bin"
            write(qt / "Qt6Core.dll", b"qt core")
            write(prefix / "bin/tls/qschannelbackend.dll", b"tls")
            write(prefix / "bin/sqldrivers/qsqlite.dll", b"sqlite")
            write(prefix / "bin/sqldrivers/qsqlodbc.dll", b"odbc")
        elif platform.startswith("macos-"):
            qt = prefix / "NeverD Harness.app/Contents/Frameworks"
            framework = qt / "QtCore.framework"
            write(framework / "Versions/A/QtCore", MACHO)
            write(framework / "Versions/A/Resources/Info.plist", b"plist")
            (framework / "Versions/Current").symlink_to("A")
            write(prefix / "NeverD Harness.app/Contents/PlugIns/tls/libqsecuretransportbackend.dylib", b"tls")
        else:
            qt = prefix / "lib"
            write(qt / "libQt6Core.so.6", b"qt core")
            write(prefix / "plugins/tls/libqopensslbackend.so", b"tls")
            write(prefix / "plugins/sqldrivers/libqsqlite.so", b"sqlite")
        write(prefix / "bin/Qt6Unused.dll" if windows else qt / "libQt6Unused.so.6", b"unused")
        return prefix, qt

    def stage(self, root, platform, separate=False):
        prefix, qt = self.make_source(root, platform)
        windows = platform.startswith("windows-")
        suffix = ".exe" if windows else ""
        if windows:
            library = qt / "Qt6Core.dll"
        elif platform.startswith("macos-"):
            library = qt / "QtCore.framework/Versions/A/QtCore"
        else:
            library = qt / "libQt6Core.so.6"

        def collect(binaries, search, **kwargs):
            if kwargs.get("allow_qt") and any(path.name.startswith("neverd-harness") for path in binaries):
                return [library]
            return []

        source = prefix
        kwargs = {}
        if separate:
            source = root / "core"
            write(source / "bin" / ("neverd" + suffix))
            kwargs["tui_source"] = prefix
        payload = root / "payload"
        with mock.patch.object(pack, "collect_runtime", side_effect=collect), \
                mock.patch.object(pack, "rewrite_macos"), mock.patch.object(pack, "sign_macos"):
            pack.stage_payload(source, payload, platform, **kwargs)
        return payload

    def test_terminal_and_alias_are_packaged_for_every_platform(self):
        for platform in ("linux-x86_64", "linux-arm64", "macos-arm64", "windows-x64", "windows-arm64"):
            with self.subTest(platform=platform), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                windows = platform.startswith("windows-")
                if not windows and os.name == "nt":
                    self.skipTest("requires symbolic links")
                payload = self.stage(root, platform)
                binary = payload / "bin"
                suffix = ".exe" if windows else ""
                for name in ("neverd-harness-tui", "neverd-harness", "neverd-harness-python"):
                    self.assertTrue((binary / (name + suffix)).is_file())
                if windows:
                    self.assertEqual((binary / "ndh-tui.cmd").read_bytes(),
                                     b'@"%~dp0neverd-harness-tui.exe" %*' + bytes([13, 10]))
                    self.assertTrue((binary / "Qt6Core.dll").is_file())
                    self.assertFalse((binary / "qt-plugins/sqldrivers/qsqlodbc.dll").exists())
                else:
                    self.assertEqual(os.readlink(binary / "ndh-tui"), "neverd-harness-tui")
                if platform.startswith("macos-"):
                    framework = binary / "QtCore.framework"
                    self.assertTrue((framework / "Versions/A/Resources/Info.plist").is_file())
                    self.assertEqual(
                        pack.bundled_loader_path(binary / "neverd-harness-tui",
                                                 "@rpath/QtCore.framework/Versions/A/QtCore", binary),
                        "@rpath/QtCore.framework/Versions/A/QtCore")
                elif platform.startswith("linux-"):
                    self.assertTrue((binary / "libQt6Core.so.6").is_file())
                self.assertTrue(list((binary / "qt-plugins/tls").iterdir()))
                self.assertIn("Plugins = qt-plugins", (binary / "qt.conf").read_text())
                self.assertEqual(
                    (payload / "share/neverd-harness/licenses/monty/Monty-LICENSE.txt").read_bytes(),
                    b"monty license")
                for path in payload.rglob("*"):
                    self.assertNotIn(path.name, {"neverd-gui", "neverd-gui.exe", "neverd-harness-gui",
                                                 "neverd-harness-gui.exe", "signature", "NeverD Harness.app"})
                    self.assertNotIn("Qt6Unused", path.name)
                with mock.patch.object(pack.os, "access", return_value=False):
                    # Windows archives cannot be produced with symlinks; the
                    # verification below only checks the staged files.
                    if platform.startswith("linux-"):
                        write(binary / "neverd-cli")
                    pack.verify_standalone(payload, platform)
                    (binary / "QtWidgets").mkdir()
                    write(binary / "neverd-harness-gui")
                    with self.assertRaisesRegex(SystemExit, "must not include"):
                        pack.verify_standalone(payload, platform)

    @unittest.skipIf(os.name == "nt", "requires symbolic links")
    def test_separate_terminal_source_and_missing_backend(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            payload = self.stage(root, "windows-x64", separate=True)
            self.assertTrue((payload / "bin/ndh-tui.cmd").is_file())

    def test_missing_terminal_components_fail(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            prefix, _ = self.make_source(root, "windows-x64")
            (prefix / "bin/neverd-harness.exe").unlink()
            with self.assertRaisesRegex(FileNotFoundError, "neverd-harness.exe"):
                pack.stage_payload(prefix, root / "missing-backend", "windows-x64")
            (prefix / "bin/neverd-harness-tui.exe").unlink()
            write(prefix / "bin/neverd-harness.exe")
            with self.assertRaisesRegex(FileNotFoundError, "neverd-harness-tui"):
                pack.stage_payload(prefix, root / "missing-tui", "windows-x64")
            core = root / "core"
            write(core / "bin/neverd.exe")
            with self.assertRaisesRegex(FileNotFoundError, "requires neverd-harness-tui"):
                pack.package_cli(source=core, release_id="test", output=root / "dist",
                                 platform_id="windows-x64", verify=False, require_tui=True)

    def test_linux_runtime_collection_includes_qt_only_for_terminal(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            program = write(root / "neverd-harness-tui", b"program")
            qt = write(root / "lib/libQt6Core.so.6", b"qt")

            def elf(path):
                return Path(path) in (program, qt)

            def needed(path):
                return ["libQt6Core.so.6"] if Path(path) == program else []

            with mock.patch.object(pack, "is_elf", side_effect=elf), \
                    mock.patch.object(pack, "ldd_dependencies", return_value=[]), \
                    mock.patch.object(pack, "elf_dependencies", side_effect=needed), \
                    mock.patch.object(pack, "resolve_elf_dependency", return_value=qt):
                self.assertEqual(pack.collect_runtime([program], [qt.parent]), [])
                self.assertEqual(pack.collect_runtime([program], [qt.parent], allow_qt=True), [qt])


if __name__ == "__main__":
    unittest.main()
