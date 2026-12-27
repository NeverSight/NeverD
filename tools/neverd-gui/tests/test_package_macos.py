"""Pure-file tests; importing the helper does not run packaging commands."""
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock
import plistlib


SPEC = importlib.util.spec_from_file_location("package_macos", Path(__file__).parents[1] / "package_macos.py")
PACKAGE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(PACKAGE)
OPTIONAL = ("libqsqlmimer.dylib", "libqsqlodbc.dylib", "libqsqlpsql.dylib")


class SqlDriverDeploymentTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name).resolve()

    def bundle(self, name="case"):
        bundle = self.root / name / "NeverD.app"
        drivers = bundle / "Contents/PlugIns/sqldrivers"
        drivers.mkdir(parents=True)
        for name in ("libqsqlite.dylib", *OPTIONAL):
            (drivers / name).write_text(name)
        return bundle, drivers

    def assert_optional_unchanged(self, drivers):
        for name in OPTIONAL:
            self.assertEqual((drivers / name).read_text(), name)

    def test_keeps_sqlite_and_localstorage_removes_three_optional_drivers(self):
        bundle, drivers = self.bundle()
        retained = ("Contents/Frameworks/QtSql.framework/keep",
                    "Contents/Frameworks/QtQmlLocalStorage.framework/keep",
                    "Contents/Resources/qml/QtQuick/LocalStorage/keep")
        for relative in retained:
            path = bundle / relative
            path.parent.mkdir(parents=True)
            path.write_text(relative)
        PACKAGE.validate_and_prune_sql_drivers(bundle)
        self.assertEqual({p.name for p in drivers.iterdir()}, {"libqsqlite.dylib"})
        self.assertEqual((drivers / "libqsqlite.dylib").read_text(), "libqsqlite.dylib")
        for relative in retained:
            self.assertEqual((bundle / relative).read_text(), relative)


    def test_sqlite_alone_is_supported(self):
        bundle, drivers = self.bundle()
        for name in OPTIONAL:
            (drivers / name).unlink()
        PACKAGE.validate_and_prune_sql_drivers(bundle)
        self.assertEqual((drivers / "libqsqlite.dylib").read_text(), "libqsqlite.dylib")

    def test_missing_sqlite_fails_before_removing_optional_drivers(self):
        bundle, drivers = self.bundle()
        (drivers / "libqsqlite.dylib").unlink()
        with self.assertRaises(RuntimeError):
            PACKAGE.validate_and_prune_sql_drivers(bundle)
        self.assert_optional_unchanged(drivers)

    def test_invalid_entries_fail_before_removing_optional_drivers(self):
        kinds = ("unknown-file", "unknown-directory", "unknown-symlink",
                 "sqlite-directory", "sqlite-symlink", "sqlite-dangling-symlink",
                 "optional-symlink")
        for kind in kinds:
            with self.subTest(kind=kind):
                bundle, drivers = self.bundle(kind)
                bad = drivers / ("libqsqlite.dylib" if kind.startswith("sqlite-") else
                                 OPTIONAL[0] if kind == "optional-symlink" else "zz-unknown")
                if bad.exists():
                    bad.unlink()
                if kind.endswith("directory"):
                    bad.mkdir()
                elif kind.endswith("symlink"):
                    target = self.root / (kind + "-outside")
                    if "dangling" not in kind:
                        target.write_text(bad.name)
                    bad.symlink_to(target)
                else:
                    bad.write_text("unknown")
                with self.assertRaises(RuntimeError):
                    PACKAGE.validate_and_prune_sql_drivers(bundle)
                self.assert_optional_unchanged(drivers)
                self.assertTrue(bad.exists() or bad.is_symlink())

    def test_symlink_ancestors_fail_without_touching_external_driver_files(self):
        for level in range(5):
            with self.subTest(level=level):
                bundle, drivers = self.bundle("link-" + str(level))
                ancestor = (bundle.parent, bundle, bundle / "Contents",
                            bundle / "Contents/PlugIns", drivers)[level]
                relative = drivers.relative_to(ancestor)
                outside = self.root / ("outside-link-" + str(level))
                ancestor.rename(outside)
                ancestor.symlink_to(outside, target_is_directory=True)
                with self.assertRaises(RuntimeError):
                    PACKAGE.validate_and_prune_sql_drivers(bundle)
                self.assert_optional_unchanged(outside / relative)
                self.assertTrue(ancestor.is_symlink())

    def test_nondirectory_ancestors_fail_without_removing_optional_drivers(self):
        for level in range(5):
            with self.subTest(level=level):
                bundle, drivers = self.bundle("file-" + str(level))
                ancestor = (bundle.parent, bundle, bundle / "Contents",
                            bundle / "Contents/PlugIns", drivers)[level]
                relative = drivers.relative_to(ancestor)
                outside = self.root / ("outside-file-" + str(level))
                ancestor.rename(outside)
                ancestor.write_text("not a directory")
                with self.assertRaises(RuntimeError):
                    PACKAGE.validate_and_prune_sql_drivers(bundle)
                self.assert_optional_unchanged(outside / relative)
                self.assertEqual(ancestor.read_text(), "not a directory")

    def test_absent_sql_directory_is_allowed_without_deployed_sql_consumers(self):
        for relative in ("", "Contents/PlugIns"):
            with self.subTest(existing=relative):
                bundle = self.root / ("no-sql-" + str(len(relative))) / "NeverD.app"
                (bundle / relative).mkdir(parents=True)
                before = sorted(str(p.relative_to(bundle)) for p in bundle.rglob("*"))
                PACKAGE.validate_and_prune_sql_drivers(bundle)
                self.assertEqual(sorted(str(p.relative_to(bundle)) for p in bundle.rglob("*")), before)

    def test_absent_sql_directory_is_rejected_for_each_deployed_sql_consumer(self):
        consumers = ("Contents/Frameworks/QtSql.framework",
                     "Contents/Frameworks/QtQmlLocalStorage.framework",
                     "Contents/Resources/qml/QtQuick/LocalStorage")
        for index, relative in enumerate(consumers):
            with self.subTest(consumer=relative):
                bundle = self.root / ("consumer-" + str(index)) / "NeverD.app"
                marker = bundle / relative
                marker.mkdir(parents=True)
                with self.assertRaises(RuntimeError):
                    PACKAGE.validate_and_prune_sql_drivers(bundle)
                self.assertTrue(marker.is_dir())
                self.assertFalse((bundle / "Contents/PlugIns/sqldrivers").exists())


class WorkbenchInputTests(unittest.TestCase):
    def test_bin_bundle_precedes_older_gui_layouts_and_excludes_cli(self):
        with tempfile.TemporaryDirectory() as folder:
            build = Path(folder)
            (build / "bin").mkdir()
            (build / "bin/neverd").touch()
            with self.assertRaises(FileNotFoundError):
                PACKAGE.workbench_input(build)
            for relative in ("Applications/NeverD.app/Contents/MacOS/NeverD", "bin/neverd-gui",
                             "bin/neverd-gui.app/Contents/MacOS/neverd-gui"):
                executable = build / relative
                executable.parent.mkdir(parents=True, exist_ok=True)
                executable.touch()
                self.assertEqual(PACKAGE.workbench_input(build), executable)


class HarnessBundleInputsTests(unittest.TestCase):
    def test_build_option_selects_the_bundled_harness(self):
        with tempfile.TemporaryDirectory() as root:
            build = Path(root) / "build"
            bundle = Path(root) / "NeverD.app"
            cache = build / "CMakeCache.txt"
            manifest = build / "harness-ui/plugin.json"
            manifest.parent.mkdir(parents=True)
            manifest.write_text(json.dumps({"components": [
                {"entry": {"library": "libneverd-harness-ui.so"}}
            ]}), encoding="utf-8")
            cache.write_text("NEVERD_BUILD_HARNESS:BOOL=OFF\n", encoding="utf-8")
            self.assertEqual(PACKAGE.harness_inputs(build, bundle), [])
            cache.write_text("NEVERD_BUILD_HARNESS:STRING=AUTO\nNEVERD_HARNESS_ENABLED:INTERNAL=OFF\n",
                             encoding="utf-8")
            self.assertEqual(PACKAGE.harness_inputs(build, bundle), [])
            cache.write_text("NEVERD_BUILD_HARNESS:STRING=AUTO\nNEVERD_HARNESS_ENABLED:INTERNAL=ON\n",
                             encoding="utf-8")
            self.assertEqual(len(PACKAGE.harness_inputs(build, bundle)), 6)
            cache.write_text("NEVERD_BUILD_HARNESS:BOOL=ON\n", encoding="utf-8")
            inputs = PACKAGE.harness_inputs(build, bundle)
            self.assertEqual([path.relative_to(bundle).as_posix() for _, _, path in inputs], [
                "Contents/MacOS/neverd-harness",
                "Contents/PlugIns/neverd-harness-ui/plugin.json",
                "Contents/PlugIns/neverd-harness-ui/libneverd-harness-ui.so",
                "Contents/MacOS/neverd-harness-python",
                "Contents/Resources/licenses/monty/monty.cdx.json",
                "Contents/Resources/licenses/monty/Monty-LICENSE.txt",
            ])
            self.assertEqual(inputs[4][1], build / "harness-gui/harness/harness-python/monty.cdx.json")
            self.assertTrue(inputs[5][1].is_file())
            joint_manifest = build / "tools/neverd-gui/harness-ui/plugin.json"
            joint_manifest.parent.mkdir(parents=True)
            manifest.rename(joint_manifest)
            cache.write_text("CMAKE_PROJECT_NAME:STATIC=NeverD\nNEVERD_HARNESS_ENABLED:INTERNAL=ON\n",
                             encoding="utf-8")
            self.assertEqual(PACKAGE.harness_inputs(build, bundle)[1][1], joint_manifest)
            self.assertEqual(PACKAGE.harness_inputs(build, bundle)[4][1],
                             build / "tools/neverd-harness/harness-python/monty.cdx.json")
            bundled = build / "bin/neverd-gui.app/Contents/PlugIns/neverd-harness-ui/plugin.json"
            bundled.parent.mkdir(parents=True)
            bundled.write_bytes(joint_manifest.read_bytes())
            self.assertEqual(PACKAGE.harness_inputs(build, bundle)[1][1], bundled)


class FrameworkDeploymentTests(unittest.TestCase):
    def test_copied_dylib_uses_its_original_loader_sibling(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            app = root / "NeverD.app"
            frameworks = app / "Contents/Frameworks"
            frameworks.mkdir(parents=True)
            provider = root / "icu/lib"
            provider.mkdir(parents=True)
            qt_libs = root / "qt/lib"
            qt_libs.mkdir(parents=True)
            engine = frameworks / "libneverd.dylib"
            uc = provider / "libicuuc.77.dylib"
            data = provider / "libicudata.77.dylib"
            for file in (engine, uc, data):
                file.write_bytes(bytes.fromhex("cffaedfe") + file.name.encode())
            (qt_libs / data.name).write_bytes(b"not the engine's provider")
            deps = {engine.name: [str(uc)], uc.name: ["@loader_path/" + data.name]}
            origins = set()
            with mock.patch.object(PACKAGE, "output", return_value=str(qt_libs)), \
                    mock.patch.object(PACKAGE, "install_id", return_value=None), \
                    mock.patch.object(PACKAGE, "dependencies", side_effect=lambda p: deps.get(p.name, [])), \
                    mock.patch.object(PACKAGE, "rpaths", return_value=[]), mock.patch.object(PACKAGE, "run"):
                PACKAGE.repair_dependencies(app, root / "qt", origins)
                self.assertEqual((frameworks / data.name).read_bytes(), data.read_bytes())
                self.assertIn(data, origins)
                self.assertNotIn(qt_libs / data.name, origins)
                # A missing sibling must not be satisfied from an unrelated Qt installation.
                (frameworks / data.name).unlink()
                data.unlink()
                with self.assertRaisesRegex(RuntimeError, "libicudata"):
                    PACKAGE.repair_dependencies(app, root / "qt", origins)
                (frameworks / uc.name).unlink()
                data.symlink_to(qt_libs / data.name)
                with self.assertRaisesRegex(RuntimeError, "Escaping loader dependency"):
                    PACKAGE.repair_dependencies(app, root / "qt", origins)
                self.assertFalse((frameworks / data.name).exists())

    def test_public_command_and_gui_resolve_from_their_own_executable_directory(self):
        with tempfile.TemporaryDirectory() as directory:
            prefix = Path(directory).resolve()
            app = prefix / "NeverD Harness.app"
            framework = app / "Contents/Frameworks/libtest.dylib"
            framework.parent.mkdir(parents=True)
            framework.touch()
            public = prefix / "bin/neverd-harness"
            public.parent.mkdir()
            gui = app / "Contents/MacOS/NeverD Harness"
            gui.parent.mkdir()
            self.assertEqual(PACKAGE.resolve_embedded(
                "@executable_path/../NeverD Harness.app/Contents/Frameworks/libtest.dylib", public, app), framework)
            self.assertEqual(PACKAGE.resolve_embedded("@executable_path/../Frameworks/libtest.dylib", gui, app), framework)

    def test_version_only_framework_gets_relative_bundle_links(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root).resolve()
            source = root / "source/Python.framework"
            version = source / "Versions/3.14"
            (version / "Resources").mkdir(parents=True)
            (version / "Python").write_bytes(bytes.fromhex("cffaedfe"))
            (version / "Resources/Info.plist").write_bytes(plistlib.dumps({
                "CFBundleExecutable": "Python", "CFBundlePackageType": "FMWK"}))
            frameworks = root / "Frameworks"
            origins = set()
            PACKAGE.copy_dependency(version / "Python",
                                    Path("Python.framework/Versions/3.14/Python"),
                                    frameworks, origins)
            copied = frameworks / "Python.framework"
            self.assertEqual((copied / "Versions/Current").readlink(), Path("3.14"))
            self.assertEqual((copied / "Python").resolve(), copied / "Versions/3.14/Python")
            self.assertEqual((copied / "Resources").resolve(), copied / "Versions/3.14/Resources")
            self.assertFalse((source / "Versions/Current").exists())
            self.assertFalse((source / "Python").exists())
            self.assertEqual(origins, {(version / "Python").resolve()})


class HypervisorSigningTests(unittest.TestCase):
    def test_final_recursive_signing_preserves_and_checks_engine_host_entitlements(self):
        with tempfile.TemporaryDirectory() as root:
            bundle = Path(root) / "NeverD.app"
            paths = [bundle / name for name in ("Contents/MacOS/neverd-mcp", "Contents/MacOS/neverd-worker",
                     "Contents/MacOS/NeverD", "Contents/Frameworks/libneverd.dylib")]
            for path in paths:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(bytes.fromhex("cffaedfe"))
            entitlements = Path(root) / "hypervisor.plist"
            with (mock.patch.object(PACKAGE, "run") as run,
                  mock.patch.object(PACKAGE, "output", return_value=plistlib.dumps(
                      {"com.apple.security.hypervisor": True}).decode())):
                PACKAGE.sign_bundle(bundle, entitlements)
            leaf_calls = [c.args for c in run.call_args_list if c.args[-1] in paths]
            self.assertEqual(len(leaf_calls), 4)
            self.assertEqual(sorted(c[-1] for c in leaf_calls if "--entitlements" in c), paths[:2])
            run.assert_any_call("codesign", "--force", "--deep", "--sign", "-",
                                "--preserve-metadata=entitlements", bundle)

    def test_missing_worker_entitlement_fails_packaging(self):
        with tempfile.TemporaryDirectory() as root:
            with (mock.patch.object(PACKAGE, "run"),
                  mock.patch.object(PACKAGE, "output", return_value=plistlib.dumps({}).decode())):
                with self.assertRaisesRegex(RuntimeError, "lost its Hypervisor entitlement"):
                    PACKAGE.sign_bundle(Path(root), Path(root) / "entitlements.plist")


if __name__ == "__main__":
    unittest.main()
