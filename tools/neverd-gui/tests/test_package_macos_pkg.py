"""Linux-compatible tests for the macOS installer builder."""
import contextlib
import copy
import os
from pathlib import Path
import plistlib
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import package_macos_pkg as package


class MacOSInstallerTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.work = Path(self.temporary.name)
        self.root = self.work / "pkg root"
        (self.root / "Applications").mkdir(parents=True)
        self.output = self.work / "NeverD.pkg"
        self.bundles = [
            {"RootRelativeBundlePath": "Applications/NeverD.app", "BundleIsRelocatable": True,
             "BundleIsVersionChecked": True, "BundleOverwriteAction": "upgrade",
             "ChildBundles": [{"RootRelativeBundlePath": "Applications/NeverD.app/Contents/Frameworks/QtCore.framework",
                               "BundleIsRelocatable": True}]},
            {"RootRelativeBundlePath": "Applications/NeverD Harness.app", "BundleIsRelocatable": True,
             "BundleIsVersionChecked": False},
        ]

    def test_builds_installer_with_every_bundle_non_relocatable(self):
        for fmt in (plistlib.FMT_XML, plistlib.FMT_BINARY):
            with self.subTest(fmt=fmt):
                calls = []
                captured = []

                def fake_run(*args):
                    args = [str(arg) for arg in args]
                    calls.append(args)
                    if args[1] == "--analyze":
                        Path(args[-1]).write_bytes(plistlib.dumps(self.bundles, fmt=fmt))
                    else:
                        captured.append(plistlib.loads(Path(args[args.index("--component-plist") + 1]).read_bytes()))

                with mock.patch.object(package, "run", side_effect=fake_run):
                    package.build(self.root, "3389.0.1", self.output)

                expected = copy.deepcopy(self.bundles)
                expected[0]["BundleIsRelocatable"] = False
                expected[0]["ChildBundles"][0]["BundleIsRelocatable"] = False
                expected[1]["BundleIsRelocatable"] = False
                self.assertEqual(captured, [expected])
                self.assertEqual(len(calls), 2)
                component = calls[0][-1]
                self.assertEqual(calls[0], ["pkgbuild", "--analyze", "--root", str(self.root), component])
                self.assertEqual(calls[1], ["pkgbuild", "--root", str(self.root), "--component-plist", component,
                                            "--identifier", "dev.neversight.neverd", "--version", "3389.0.1",
                                            "--install-location", "/", str(self.output)])
                self.assertFalse(Path(component).is_relative_to(self.root))
                self.assertFalse(Path(component).exists())

    def test_analysis_failure_does_not_build_installer(self):
        with mock.patch.object(package, "run", side_effect=RuntimeError("analysis failed")) as run:
            with self.assertRaisesRegex(RuntimeError, "analysis failed"):
                package.build(self.root, "3389.0.1", self.output)
        self.assertEqual(run.call_count, 1)

    def test_empty_component_list(self):
        bundles = []
        package.disable_relocation(bundles)
        self.assertEqual(bundles, [])


class MacOSInstallerDesktopTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.work = Path(self.temporary.name)
        self.desktop = self.work / "desktop"
        self.output = self.work / "NeverD.pkg"
        self.files = {
            "NeverD.app/Contents/MacOS/NeverD": b"gui",
            "NeverD.app/Contents/Frameworks/QtCore.framework/Versions/A/QtCore": b"qt",
            "NeverD Harness.app/Contents/MacOS/NeverD Harness": b"harness",
            "bin/neverd": bytes.fromhex("cffaedfe") + b"cli",
            "bin/neverd-harness-tui": b"tui",
            "bin/skills/neverd-cli/SKILL.md": b"skill",
            **{f"bin/skills/neverd-cli/references/{name}.md": name.encode()
               for name in ("feature-map", "language-recovery", "local-workflows", "offline-web")},
            "include/neverd/gui/GuiPluginUi.h": b"header",
            "share/neverd/LICENSE": b"license",
            "share/neverd/NOTICE": b"notice",
            "share/neverd/licenses/Monty-LICENSE.txt": b"monty",
            "share/neverd-harness/licenses/LICENSE": b"harness license",
            "share/neverd-harness-gui/licenses/NOTICE": b"harness gui notice",
        }
        for product, shortcut in (("NeverD", "nd-gui"), ("NeverD Harness", "ndh-gui")):
            self.files[f"bin/{shortcut}"] = (
                f'#!/bin/sh\nexec "$(/usr/bin/dirname "$0")/../{product}.app/Contents/MacOS/{product}" "$@"\n'
            ).encode()
        for name, content in self.files.items():
            self.write(name, content)
        self.write("NeverD.app/Contents/Resources/signature/elf/db", b"database")
        self.write("signature/db", b"database")
        (self.desktop / "bin/signature").symlink_to("../NeverD.app/Contents/Resources/signature")
        (self.desktop / "NeverD.app/Contents/MacOS/signature").symlink_to("../Resources/signature")
        (self.desktop / "bin/nd").symlink_to("neverd")
        (self.desktop / "bin/ndh-tui").symlink_to("neverd-harness-tui")
        (self.desktop / "bin/helper").symlink_to("../NeverD.app/Contents/MacOS/NeverD")
        framework = self.desktop / "NeverD.app/Contents/Frameworks/QtCore.framework"
        (framework / "Versions/Current").symlink_to("A")
        self.calls = []

    def write(self, name, content):
        path = self.desktop / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)

    def patched(self, runner):
        stack = contextlib.ExitStack()
        stack.enter_context(mock.patch.object(package, "run", side_effect=runner))
        stack.enter_context(mock.patch.object(package, "dependencies", return_value=[
            "@loader_path/../NeverD.app/Contents/Frameworks/libneverd.dylib", "/usr/lib/libSystem.B.dylib"]))
        stack.enter_context(mock.patch.object(package, "rpaths", return_value=[
            "@loader_path", "@loader_path/../NeverD.app/Contents/Frameworks",
            "@loader_path/../NeverD Harness.app/Contents/Frameworks"]))
        self.sign = stack.enter_context(mock.patch.object(package, "sign_bundle"))
        return stack

    def test_desktop_distribution_installs_all_files_except_signatures(self):
        snapshots = {}

        def runner(*args):
            args = [str(arg) for arg in args]
            self.calls.append(args)
            if args[:2] == ["pkgbuild", "--analyze"]:
                Path(args[-1]).write_bytes(plistlib.dumps([
                    {"RootRelativeBundlePath": "Applications/NeverD.app", "BundleIsRelocatable": True},
                    {"RootRelativeBundlePath": "Applications/NeverD Harness.app", "BundleIsRelocatable": True},
                ]))
            elif args[0] == "pkgbuild":
                root = Path(args[args.index("--root") + 1])
                snapshots["root"] = root
                snapshots["components"] = plistlib.loads(Path(args[args.index("--component-plist") + 1]).read_bytes())
                for path in root.rglob("*"):
                    if path.is_symlink():
                        snapshots[path.relative_to(root).as_posix()] = ("link", os.readlink(path))
                    elif path.is_file():
                        snapshots[path.relative_to(root).as_posix()] = ("file", path.read_bytes())
                self.assertEqual((root / "usr/local/bin/helper").read_bytes(), b"gui")

        argv = ["package_macos_pkg.py", "--desktop", str(self.desktop), "--version", "3389.0.1", str(self.output)]
        with self.patched(runner), mock.patch.object(sys, "argv", argv):
            package.main()

        for name, content in self.files.items():
            installed = ("Applications/" if name.split("/")[0].endswith(".app") else "usr/local/") + name
            with self.subTest(name=name):
                self.assertIn(installed, snapshots)
                if name not in ("bin/nd-gui", "bin/ndh-gui"):
                    self.assertEqual(snapshots[installed], ("file", content))
        self.assertEqual(snapshots["usr/local/bin/nd"], ("link", "neverd"))
        self.assertEqual(snapshots["usr/local/bin/ndh-tui"], ("link", "neverd-harness-tui"))
        self.assertEqual(snapshots["Applications/NeverD.app/Contents/Frameworks/QtCore.framework/Versions/Current"],
                         ("link", "A"))
        for shortcut, product in (("nd-gui", "NeverD"), ("ndh-gui", "NeverD Harness")):
            self.assertIn(f'/Applications/{product}.app/Contents/MacOS/{product}'.encode(),
                          snapshots[f"usr/local/bin/{shortcut}"][1])
        self.assertFalse(any("signature" in Path(name).parts for name in snapshots))
        self.assertEqual([bundle["BundleIsRelocatable"] for bundle in snapshots["components"]], [False, False])
        changes = [call[1:4] for call in self.calls if call[0] == "install_name_tool"]
        self.assertEqual(changes, [
            ["-change", "@loader_path/../NeverD.app/Contents/Frameworks/libneverd.dylib",
             "/Applications/NeverD.app/Contents/Frameworks/libneverd.dylib"],
            ["-rpath", "@loader_path/../NeverD.app/Contents/Frameworks",
             "/Applications/NeverD.app/Contents/Frameworks"],
            ["-rpath", "@loader_path/../NeverD Harness.app/Contents/Frameworks",
             "/Applications/NeverD Harness.app/Contents/Frameworks"],
        ])
        self.assertEqual(self.sign.call_count, 1)
        self.assertEqual(self.sign.call_args.args[0].name, "NeverD.app")
        self.assertFalse(snapshots["root"].exists())
        # The source distribution and its signature database remain unchanged.
        self.assertTrue((self.desktop / "NeverD.app/Contents/Resources/signature/elf/db").is_file())
        for name, content in self.files.items():
            self.assertEqual((self.desktop / name).read_bytes(), content)

    def test_persistent_stage_can_be_signed_before_building(self):
        root = self.work / "prepared"
        argv = ["package_macos_pkg.py", "--desktop", str(self.desktop), "--stage-root", str(root)]
        with self.patched(lambda *args: self.calls.append(args)), mock.patch.object(sys, "argv", argv):
            package.main()
            self.assertTrue((root / "usr/local/bin/skills/neverd-cli/SKILL.md").is_file())
            self.assertFalse(any(call[0] == "pkgbuild" for call in self.calls))
            with self.assertRaises(FileExistsError):
                package.main()
            (root / "usr/local/bin/signature").symlink_to("neverd")
            with self.assertRaisesRegex(ValueError, "signature database"):
                package.build(root, "3389.0.1", self.output)
        self.assertFalse(any(call[0] == "pkgbuild" for call in self.calls))

    def test_incomplete_or_unknown_distribution_is_rejected(self):
        (self.desktop / "unexpected.txt").write_text("do not drop")
        with self.assertRaisesRegex(ValueError, "Unexpected desktop distribution entry"):
            package.stage_desktop(self.desktop, self.work / "unknown")
        (self.desktop / "unexpected.txt").unlink()
        (self.desktop / "bin/skills/neverd-cli/SKILL.md").unlink()
        with mock.patch.object(package, "run") as run:
            with self.assertRaisesRegex(FileNotFoundError, "SKILL.md"):
                package.build_desktop(self.desktop, "3389.0.1", self.output)
        run.assert_not_called()


if __name__ == "__main__":
    unittest.main()
