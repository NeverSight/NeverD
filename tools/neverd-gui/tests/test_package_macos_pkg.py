"""Linux-compatible tests for the macOS installer builder."""
import copy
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


if __name__ == "__main__":
    unittest.main()
