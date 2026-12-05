"""Exercise the desktop packaging targets with a small install component."""

import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile


MODULE = Path(__file__).resolve().parents[3] / "cmake/NeverDDesktopArchives.cmake"


class DesktopArchives(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="neverd archive ")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.build = self.root / "build"
        self.dist = self.build / "dist"
        (self.root / "program").write_text("#!/bin/sh\necho desktop-package-test\n")
        (self.root / "CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 3.24)
project(DesktopFixture VERSION 1.2.3 LANGUAGES NONE)
add_custom_target(neverd-desktop)
set(CMAKE_INSTALL_DEFAULT_COMPONENT_NAME NeverDDesktop)
foreach(name neverd-qt neverd-worker neverd-mcp neverd-agent-qt neverd-agent)
  install(PROGRAMS program DESTINATION bin RENAME "${name}${CMAKE_EXECUTABLE_SUFFIX}")
endforeach()
if(NOT OMIT_CLI)
  install(PROGRAMS program DESTINATION bin RENAME "neverd${CMAKE_EXECUTABLE_SUFFIX}")
endif()
foreach(name neverd-qt neverd-agent-qt)
  install(FILES program DESTINATION share/applications RENAME "${name}.desktop")
  install(FILES program DESTINATION share/icons/hicolor/scalable/apps RENAME "${name}.svg")
  install(FILES program DESTINATION share/mime/packages RENAME "${name}.xml")
endforeach()
install(FILES program DESTINATION share/neverd RENAME dependency-audit.txt)
install(FILES program DESTINATION sdk COMPONENT Other)
include("@MODULE@")
""".replace("@MODULE@", MODULE.as_posix()))

    def configure(self, system, *options):
        toolchain = []
        if not (system == "Windows" and sys.platform == "win32" or
                system == "Linux" and sys.platform.startswith("linux")):
            toolchain = [f"-DCMAKE_SYSTEM_NAME={system}", "-DCMAKE_SYSTEM_PROCESSOR=AMD64"]
            if sys.platform == "win32" and not shutil.which("ninja"):
                self.skipTest("Windows cross-configuration needs Ninja")
        if shutil.which("ninja"):
            toolchain.extend(["-G", "Ninja"])
        subprocess.run(["cmake", "-S", self.root, "-B", self.build, *toolchain, *options],
                       check=True, stdout=subprocess.PIPE)

    def package(self, target="archive", check=True):
        result = subprocess.run(["cmake", "--build", self.build, "--target", "neverd-desktop-" + target,
                                 "--config", "Release"], stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True)
        if check:
            self.assertEqual(result.returncode, 0, result.stdout)
        return result

    def test_windows_zip(self):
        self.configure("Windows")
        self.package()
        path, = self.dist.glob("*.zip")
        with zipfile.ZipFile(path) as archive:
            paths = set(archive.namelist())
            for name in ("neverd", "neverd-qt", "neverd-agent", "neverd-agent-qt"):
                self.assertIn(f"{path.stem}/bin/{name}.exe", paths)
            self.assertFalse(any("/sdk/" in name for name in paths))

    @unittest.skipIf(sys.platform == "win32", "requires POSIX executable permissions")
    def test_linux_tar_preserves_execute_permissions(self):
        self.configure("Linux")
        self.package()
        path, = self.dist.glob("*.tar.xz")
        prefix = path.name.removesuffix(".tar.xz")
        with tarfile.open(path) as archive:
            for name in ("neverd", "neverd-qt", "neverd-agent", "neverd-agent-qt", "neverd-worker"):
                self.assertTrue(archive.getmember(f"{prefix}/bin/{name}").mode & 0o111)
            self.assertFalse(any("/sdk/" in name for name in archive.getnames()))

    def test_missing_cli_stops_publication(self):
        self.configure("Linux", "-DOMIT_CLI=ON")
        result = self.package(check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("NEVERD_DESKTOP_CLI", result.stdout)
        self.assertFalse(list(self.dist.glob("*.tar.xz")))

    def test_build_paths_stop_publication(self):
        self.configure("Windows")
        for codec in ("utf-8", "utf-16le", "utf-16be"):
            with self.subTest(codec=codec):
                (self.root / "program").write_bytes(str(self.build / "private.cpp").encode(codec))
                result = self.package(check=False)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("Build-machine path in", result.stdout)
                self.assertFalse(list(self.dist.glob("*.zip")))

    def check_installed_entries(self, stage):
        for name in ("neverd", "neverd-agent", "neverd-qt", "neverd-agent-qt"):
            entry = stage / "usr/bin" / name
            self.assertEqual(entry.resolve(), stage / "opt/neverd/bin" / name)
            self.assertEqual(subprocess.check_output([entry], text=True).strip(), "desktop-package-test")
        for gui in ("neverd-qt", "neverd-agent-qt"):
            for relative in (f"applications/{gui}.desktop", f"mime/packages/{gui}.xml",
                             f"icons/hicolor/scalable/apps/{gui}.svg"):
                self.assertTrue((stage / "usr/share" / relative).is_file())
        self.assertTrue((stage / "opt/neverd/share/neverd/dependency-audit.txt").is_file())

    @unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("dpkg-deb"), "requires dpkg-deb")
    def test_native_deb(self):
        self.configure("Linux")
        self.package("deb")
        path, = self.dist.glob("*.deb")
        info = subprocess.check_output(["dpkg-deb", "-f", path, "Package", "Version"], text=True)
        self.assertIn("Package: neverd", info)
        self.assertIn("Version: 1.2.3-1", info)
        stage = self.root / "installed"
        subprocess.run(["dpkg-deb", "-x", path, stage], check=True)
        self.check_installed_entries(stage)

    @unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("makepkg") and
                         os.getuid() != 0, "requires makepkg as an unprivileged user")
    def test_native_arch(self):
        self.configure("Linux")
        self.package("arch")
        path, = self.dist.glob("*.pkg.tar.zst")
        stage = self.root / "installed"
        stage.mkdir()
        subprocess.run(["bsdtar", "-xf", path], cwd=stage, check=True)
        self.check_installed_entries(stage)
        self.assertEqual(subprocess.check_output(["pacman", "-Qp", path], text=True).strip(),
                         "neverd 1.2.3-1")


@unittest.skipUnless(sys.platform == "darwin", "requires macOS application bundles")
class MacBundleDistribution(unittest.TestCase):
    def test_installed_bundle_uses_product_name_and_private_qt_paths(self):
        with tempfile.TemporaryDirectory(prefix="neverd bundle ") as directory:
            source = Path(directory)
            (source / "main.c").write_text("int main(void) { return 0; }\n")
            helper = MODULE.with_name("NeverDMacProduct.cmake")
            (source / "CMakeLists.txt").write_text(f'''cmake_minimum_required(VERSION 3.24)
project(MacBundle LANGUAGES C)
add_executable(neverd-agent-qt MACOSX_BUNDLE main.c)
include("{helper.as_posix()}")
neverd_install_mac_product(neverd-agent-qt "NeverD Agent")
''')
            build = source / "build"
            stage = source / "installed"
            subprocess.run(["cmake", "-S", source, "-B", build], check=True, stdout=subprocess.PIPE)
            subprocess.run(["cmake", "--build", build], check=True, stdout=subprocess.PIPE)
            dev = build / "neverd-agent-qt.app/Contents"
            (dev / "Info.plist").chmod(0o444)
            (dev / "Resources").mkdir(exist_ok=True)
            (dev / "Resources/qt.conf").write_text(f"[Paths]\nQmlImports = {build}\n")
            (dev / "MacOS/licenses").mkdir()
            (dev / "MacOS/licenses/old-build.txt").touch()
            subprocess.run(["cmake", "--install", build, "--prefix", stage], check=True, stdout=subprocess.PIPE)
            app, = stage.glob("*.app")
            self.assertEqual(app.name, "NeverD Agent.app")
            info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
            self.assertEqual(info["CFBundleName"], "NeverD Agent")
            self.assertEqual(info["CFBundleExecutable"], "NeverD Agent")
            entry, = (app / "Contents/MacOS").iterdir()
            self.assertEqual(entry.name, info["CFBundleExecutable"])
            config = (app / "Contents/Resources/qt.conf").read_text()
            self.assertIn("QmlImports = Resources/qml", config)
            self.assertNotIn(str(build), config)


if __name__ == "__main__":
    unittest.main()
