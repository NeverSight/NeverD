"""Exercise the desktop packaging targets with a small install component."""

import importlib.util
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
import unittest.mock
import zipfile


REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO))
from scripts.tests.legacy_windows_update import check_legacy_windows_update


MODULE = REPO / "cmake/NeverDDesktopArchives.cmake"
ALIASES = {"nd": "neverd", "nd-gui": "neverd-gui", "ndh": "neverd-harness",
           "ndh-gui": "neverd-harness-gui"}


class DesktopArchives(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="neverd archive ")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.build = self.root / "build"
        self.dist = self.build / "dist"
        (self.root / "program").write_text("#!/bin/sh\necho desktop-package-test\n")
        for name in ("README.md", "elf/x86/64/a.pat", "pe/x86/32/b.npat", "macho/arm/64/c.pat",
                     "linux-kernel/arm/64/rbtree.pat", "linux-kernel/x86/64/rbtree.pat",
                     "linux-kernel/x86/32/rbtree.pat", "features/rules/lib.json",
                     "features/profiles/lib.json", ".git", "reports/data"):
            item = self.root / "signatures" / name
            item.parent.mkdir(parents=True, exist_ok=True)
            item.write_text(name)
        (self.root / "CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 3.24)
project(DesktopFixture VERSION 1.2.3 LANGUAGES NONE)
add_custom_target(neverd-desktop)
set(CMAKE_INSTALL_DEFAULT_COMPONENT_NAME NeverDDesktop)
foreach(name neverd-gui neverd-worker neverd-mcp neverd-harness-gui neverd-harness)
  install(PROGRAMS program DESTINATION bin RENAME "${name}${CMAKE_EXECUTABLE_SUFFIX}")
endforeach()
if(NOT OMIT_CLI)
  install(PROGRAMS program DESTINATION bin RENAME "neverd${CMAKE_EXECUTABLE_SUFFIX}")
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT OMIT_WHOLE_CLI)
    install(PROGRAMS program DESTINATION bin RENAME neverd-cli)
  endif()
endif()
if(WIN32)
  install(FILES program DESTINATION bin RENAME neverd.dll)
endif()
foreach(name neverd-gui neverd-harness-gui)
  install(FILES program DESTINATION share/applications RENAME "${name}.desktop")
  install(FILES program DESTINATION share/icons/hicolor/scalable/apps RENAME "${name}.svg")
  install(FILES program DESTINATION share/mime/packages RENAME "${name}.xml")
endforeach()
install(FILES program DESTINATION share/neverd RENAME dependency-audit.txt)
install(FILES program DESTINATION sdk COMPONENT Other)
get_filename_component(modules "@MODULE@" DIRECTORY)
include("${modules}/NeverDCommandAliases.cmake")
include("${modules}/NeverDCliSkill.cmake")
neverd_install_cli_skill()
if(NOT OMIT_CLI)
  neverd_install_alias(neverd nd)
endif()
neverd_install_alias(neverd-gui nd-gui)
neverd_install_alias(neverd-harness ndh)
neverd_install_alias(neverd-harness-gui ndh-gui)
install(CODE [[set(signature_source "${CMAKE_CURRENT_LIST_DIR}/../signatures")]])
install(SCRIPT "${modules}/NeverDStageSignatures.cmake")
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
        if system == "Windows" and not getattr(self, "default_windows_installer", False):
            options = ("-DNEVERD_WINDOWS_INSTALLER=OFF", *options)
        subprocess.run(["cmake", "-S", self.root, "-B", self.build, *toolchain, *options],
                       check=True, stdout=subprocess.PIPE)

    def package(self, target="archive", check=True):
        result = subprocess.run(["cmake", "--build", self.build, "--target", "neverd-desktop-" + target,
                                 "--config", "Release"], stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True)
        if check:
            self.assertEqual(result.returncode, 0, result.stdout)
        return result

    def test_python_archive_requires_the_official_processor(self):
        for system, folder in (("Windows", "bin"), ("Linux", "lib64")):
            with self.subTest(system=system):
                self.build = self.root / system
                self.configure(system, "-DNEVERD_PYTHON_PLUGIN_HOST_ENABLED=ON",
                               f"-D_neverd_resource_dir={folder}")
                result = self.package(check=False)
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn(f"{folder}/plugins/architectures/zenella/zenella.py", result.stdout)

    def test_windows_zip(self):
        self.configure("Windows")
        self.package()
        path, = self.dist.glob("*.zip")
        with zipfile.ZipFile(path) as archive:
            paths = set(archive.namelist())
            self.assertEqual({name.split("/")[0] for name in paths}, {"bin", "share"})
            for name in ("neverd", "neverd-gui", "neverd-harness", "neverd-harness-gui",
                         "neverd-worker", "neverd-mcp"):
                self.assertIn(f"bin/{name}.exe", paths)
            for alias, command in ALIASES.items():
                launcher = archive.read(f"bin/{alias}.cmd")
                self.assertEqual(launcher, f'@"%~dp0{command}.exe" %*\r\n'.encode())
            self.assertIn("bin/skills/neverd-cli/SKILL.md", paths)
            self.assertIn("share/neverd/dependency-audit.txt", paths)
            self.assertIn("bin/signature/pe/x86/32/b.npat", paths)
            self.assertIn("bin/signature/features/profiles/lib.json", paths)
            self.assertFalse(any("/.git" in name or "/reports/" in name for name in paths))

    def test_legacy_windows_desktop_update(self):
        for arch, tag in (("x64", "x86_64"), ("ARM64", "aarch64")):
            with self.subTest(arch=arch):
                self.build = self.root / arch
                self.dist = self.build / "dist"
                self.configure("Windows", f"-DCMAKE_CXX_COMPILER_ARCHITECTURE_ID={arch}")
                self.package()
                archive, = self.dist.glob("*.zip")
                self.assertEqual(archive.name, f"neverd-1.2.3-windows-{tag}.zip")
                check_legacy_windows_update(self, archive, "WindowsPortableZip")

    @unittest.skipIf(sys.platform == "win32", "requires POSIX executable permissions")
    def test_linux_tar_preserves_execute_permissions(self):
        self.configure("Linux")
        self.package()
        path, = self.dist.glob("*.tar.xz")
        prefix = path.name.removesuffix(".tar.xz")
        with tarfile.open(path) as archive:
            for name in ("neverd", "neverd-cli", "neverd-gui", "neverd-harness", "neverd-harness-gui",
                         "neverd-worker"):
                self.assertTrue(archive.getmember(f"{prefix}/bin/{name}").mode & 0o111)
            for alias, command in ALIASES.items():
                link = archive.getmember(f"{prefix}/bin/{alias}")
                self.assertTrue(link.issym())
                self.assertEqual(link.linkname, command)
            self.assertFalse(any("/sdk/" in name for name in archive.getnames()))
            self.assertIn(f"{prefix}/bin/signature/elf/x86/64/a.pat", archive.getnames())

        # Verify the public /usr/bin links without requiring dpkg or makepkg.
        spec = importlib.util.spec_from_file_location(
            "package_linux", Path(__file__).parents[1] / "package_linux.py")
        package_linux = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(package_linux)
        stage = self.root / "installed"
        package_linux.system_layout(path, stage)
        self.check_installed_entries(stage)

    def test_short_commands_can_be_omitted(self):
        self.configure("Windows", "-DNEVERD_COMMAND_ALIASES=OFF")
        self.package()
        path, = self.dist.glob("*.zip")
        with zipfile.ZipFile(path) as archive:
            for alias, command in ALIASES.items():
                self.assertIn(f"bin/{command}.exe", archive.namelist())
                self.assertNotIn(f"bin/{alias}.cmd", archive.namelist())

    @unittest.skipUnless(sys.platform == "darwin", "requires codesign")
    def test_macos_signed_signature_directory(self):
        app = self.root / "NeverD.app"
        macos = app / "Contents/MacOS"
        macos.mkdir(parents=True)
        shutil.copy("/usr/bin/true", macos / "NeverD")
        # Replace the development link, without modifying its target.
        (macos / "signature").symlink_to("../../../signature")
        subprocess.run(["cmake", f"-Dsignature_source={self.root / 'signatures'}",
                        f"-Dsignature_bundle={app}", "-Dsignature_bundle_macos=ON", "-P",
                        MODULE.with_name("NeverDStageSignatures.cmake")],
                       check=True, stdout=subprocess.PIPE)
        folder = macos / "signature"
        self.assertEqual(os.readlink(folder), "../Resources/signature")
        self.assertEqual((folder / "linux-kernel/arm/64/rbtree.pat").read_text(),
                         "linux-kernel/arm/64/rbtree.pat")
        self.assertFalse((self.root / "signature").exists())
        subprocess.run(["codesign", "--force", "--sign", "-", app], check=True)
        subprocess.run(["codesign", "--verify", "--deep", "--strict", app], check=True)

    @unittest.skipUnless(sys.platform == "darwin", "requires codesign")
    def test_macos_release_bundle_omits_signatures(self):
        app = self.root / "NeverD.app"
        macos = app / "Contents/MacOS"
        macos.mkdir(parents=True)
        shutil.copy("/usr/bin/true", macos / "NeverD")
        subprocess.run(["cmake", f"-Dsignature_source={self.root / 'signatures'}",
                        f"-Dsignature_bundle={app}", "-P",
                        MODULE.with_name("NeverDStageSignatures.cmake")],
                       check=True, stdout=subprocess.PIPE)
        self.assertFalse((macos / "signature").exists())
        self.assertFalse((app / "Contents/Resources/signature").exists())
        subprocess.run(["codesign", "--force", "--sign", "-", app], check=True)
        subprocess.run(["codesign", "--verify", "--deep", "--strict", app], check=True)

    def test_uninitialized_tree_blocks_distribution_only(self):
        stage = MODULE.with_name("NeverDStageSignatures.cmake")
        args = ["cmake", f"-Dsignature_source={self.root / 'missing'}",
                f"-Dsignature_destination={self.root / 'out'}"]
        subprocess.run([*args, "-Dsignature_optional=ON", "-P", stage], check=True,
                       stdout=subprocess.PIPE)
        result = subprocess.run([*args, "-P", stage], stderr=subprocess.PIPE, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Missing signature packs", result.stderr)

    def test_missing_cli_stops_publication(self):
        self.configure("Linux", "-DOMIT_CLI=ON")
        result = self.package(check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("NEVERD_DESKTOP_CLI", result.stdout)
        self.assertFalse(list(self.dist.glob("*.tar.xz")))

    def test_linux_cli_needs_both_programs(self):
        self.configure("Linux", "-DOMIT_WHOLE_CLI=ON")
        result = self.package(check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("missing bin/neverd-cli", result.stdout)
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
        for name in ("neverd", "neverd-harness", "neverd-gui", "neverd-harness-gui"):
            entry = stage / "usr/bin" / name
            self.assertEqual(entry.resolve(), stage / "opt/neverd/bin" / name)
            self.assertEqual(subprocess.check_output([entry], text=True).strip(), "desktop-package-test")
        for alias, command in ALIASES.items():
            self.assertEqual((stage / "usr/bin" / alias).resolve(), stage / "opt/neverd/bin" / command)
        for gui in ("neverd-gui", "neverd-harness-gui"):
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


class DebianVersions(unittest.TestCase):
    @unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("dpkg-deb"), "requires dpkg-deb")
    def test_release_versions_for_both_architectures(self):
        spec = importlib.util.spec_from_file_location(
            "package_linux", REPO / "tools/neverd-gui/package_linux.py")
        package_linux = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(package_linux)
        check_output = subprocess.check_output

        def host_output(args, *rest, **kwargs):
            if args == ["dpkg", "--print-architecture"]:
                self.fail("supported target architecture should not depend on the build host")
            return check_output(args, *rest, **kwargs)

        cases = [
            ("3389.0.1-nightly.20261231", "3389.0.1.nightly.20261231-1", "neverd_3389.0.1.nightly.20261231"),
            ("3389.0.1.nightly.20261231", "3389.0.1.nightly.20261231-1", "neverd_3389.0.1.nightly.20261231"),
            ("3389.0.1", "3389.0.1-1", "neverd_3389.0.1-1"),
        ]
        for target, expected_arch in (("x86_64", "amd64"), ("amd64", "amd64"),
                                      ("aarch64", "arm64"), ("arm64", "arm64")):
            for version, expected_version, expected_name in cases:
                with self.subTest(target=target, version=version), tempfile.TemporaryDirectory() as directory:
                    work = Path(directory)
                    (work / "root").mkdir()
                    with unittest.mock.patch.object(package_linux.subprocess, "check_output", side_effect=host_output):
                        output = package_linux.build_deb(work, version, "2.39", target)
                    self.assertEqual(output.name, f"{expected_name}_{expected_arch}.deb")
                    self.assertEqual(check_output(["dpkg-deb", "-f", str(output), "Version"], text=True).strip(),
                                     expected_version)
                    self.assertEqual(check_output(["dpkg-deb", "-f", str(output), "Architecture"], text=True).strip(),
                                     expected_arch)


@unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("dpkg-deb") and shutil.which("cmake"),
                     "requires Linux, cmake and dpkg-deb")
class DebianCommandsAndSize(unittest.TestCase):
    def make_archive(self, root, full=True):
        package = root / "neverd-test"
        binary = package / "bin"
        binary.mkdir(parents=True)
        programs = ["neverd", "neverd-gui", "neverd-mcp"]
        aliases = dict(ALIASES)
        if full:
            programs += ["neverd-cli", "neverd-harness", "neverd-harness-gui", "neverd-harness-tui",
                         "neverd-harness-python", "neverd-worker", "neverd-plugin-host"]
            aliases["ndh-tui"] = "neverd-harness-tui"
        else:
            aliases = {}
        for name in programs:
            program = binary / name
            program.write_bytes(b"#!/bin/sh\necho test\n")
            program.chmod(0o755)
        for alias, command in aliases.items():
            (binary / alias).symlink_to(command)
        (binary / "qt.conf").write_text("[Paths]\n")
        (binary / "libprivate.so").write_bytes(b"x" * 1024)
        (binary / "libprivate.so").chmod(0o755)
        (binary / "signature").mkdir()
        (binary / "signature" / "empty").write_bytes(b"")
        (binary / "signature" / "data").write_bytes(b"x" * 1025)
        os.link(binary / "signature" / "data", binary / "signature" / "hardlink")
        if full:
            (binary / "signature-link").symlink_to("signature")
        archive = root / "neverd-test.tar.xz"
        with tarfile.open(archive, "w:gz") as output:
            output.add(package, arcname=package.name)
        return archive, sorted(programs + list(aliases))

    def test_all_commands_and_installed_size_for_both_architectures(self):
        for target, arch in (("x86_64", "amd64"), ("aarch64", "arm64")):
            with self.subTest(target=target), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                archive, expected = self.make_archive(root)
                subprocess.run([sys.executable, str(REPO / "tools/neverd-gui/package_linux.py"), "deb",
                                str(archive), "--version", "1.2.3", "--arch", target],
                               check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                deb = root / f"neverd_1.2.3-1_{arch}.deb"
                stage = root / "installed"
                subprocess.run(["dpkg-deb", "-x", deb, stage], check=True)
                links = sorted((stage / "usr/bin").iterdir())
                self.assertEqual([link.name for link in links], expected)
                for link in links:
                    self.assertEqual(os.readlink(link), f"../../opt/neverd/bin/{link.name}")
                    self.assertTrue(link.is_file())

                # Root, opt, neverd, bin, signature, usr and usr/bin are seven directories.
                # 10 programs and their public links, and 5 aliases with their public links
                # each occupy 1 KiB.
                size = 7 + 10 * 2 + 5 * 2
                size += 3  # qt.conf, private library, signature directory link.
                size += 2  # 1025-byte data file; the hard link and empty file add nothing.
                self.assertEqual(
                    subprocess.check_output(["dpkg-deb", "-f", deb, "Installed-Size"], text=True).strip(),
                    str(size))

    def test_minimal_package_only_links_supplied_commands(self):
        spec = importlib.util.spec_from_file_location(
            "package_linux", REPO / "tools/neverd-gui/package_linux.py")
        package_linux = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(package_linux)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            archive, expected = self.make_archive(root, full=False)
            work = root / "work"
            package_linux.system_layout(archive, work / "root")
            self.assertEqual(sorted(p.name for p in (work / "root/usr/bin").iterdir()), expected)
            deb = package_linux.build_deb(work, "1.2.3", "2.39", "amd64")
            # Seven directories, three programs and their public links, two data files
            # in bin, two KiB for the signature data.
            self.assertEqual(
                subprocess.check_output(["dpkg-deb", "-f", deb, "Installed-Size"], text=True).strip(),
                str(7 + 6 + 2 + 2))


class ArchTargetArchitecture(unittest.TestCase):
    def test_makepkg_receives_target_carch(self):
        spec = importlib.util.spec_from_file_location(
            "package_linux", REPO / "tools/neverd-gui/package_linux.py")
        package_linux = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(package_linux)
        for arch, expected in (("aarch64", "aarch64"), ("arm64", "aarch64"),
                               ("x86_64", "x86_64"), ("amd64", "x86_64")):
            with self.subTest(arch=arch), tempfile.TemporaryDirectory() as directory:
                work = Path(directory)
                with unittest.mock.patch.object(package_linux.subprocess, "run") as run:
                    output = package_linux.build_arch(work, "1.2.3", arch, "2.39")
                env = run.call_args.kwargs["env"]
                self.assertEqual(env["CARCH"], expected)
                self.assertEqual(output.name, f"neverd-1.2.3-1-{arch}.pkg.tar.zst")
                self.assertIn(f"arch=({arch})", (work / "PKGBUILD").read_text())

@unittest.skipUnless(sys.platform == "darwin", "requires macOS application bundles")
class MacBundleDistribution(unittest.TestCase):
    def test_installed_bundle_uses_product_name_and_private_qt_paths(self):
        with tempfile.TemporaryDirectory(prefix="neverd bundle ") as directory:
            source = Path(directory)
            (source / "main.c").write_text(
                '#include <string.h>\nint main(int argc, char **argv) {\n'
                '  return argc == 2 && strstr(argv[0], ".app/Contents/MacOS/") && !strcmp(argv[1], "two words") ? 23 : 1;\n}\n')
            helper = MODULE.with_name("NeverDMacProduct.cmake")
            (source / "CMakeLists.txt").write_text(f'''cmake_minimum_required(VERSION 3.24)
project(MacBundle LANGUAGES C)
add_executable(neverd-harness-gui MACOSX_BUNDLE main.c)
include("{helper.as_posix()}")
neverd_build_alias(neverd-harness-gui ndh-gui)
neverd_install_mac_product(neverd-harness-gui "NeverD Harness" ndh-gui)
''')
            build = source / "build"
            stage = source / "installed"
            subprocess.run(["cmake", "-S", source, "-B", build], check=True, stdout=subprocess.PIPE)
            subprocess.run(["cmake", "--build", build], check=True, stdout=subprocess.PIPE)
            dev = build / "neverd-harness-gui.app/Contents"
            (dev / "Info.plist").chmod(0o444)
            (dev / "Resources").mkdir(exist_ok=True)
            (dev / "Resources/qt.conf").write_text(f"[Paths]\nQmlImports = {build}\n")
            (dev / "MacOS/signature").symlink_to("../../../signature")
            (dev / "MacOS/licenses").mkdir()
            (dev / "MacOS/licenses/old-build.txt").touch()
            subprocess.run(["cmake", "--install", build, "--prefix", stage], check=True, stdout=subprocess.PIPE)
            app, = stage.glob("*.app")
            self.assertEqual(app.name, "NeverD Harness.app")
            info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
            self.assertEqual(info["CFBundleName"], "NeverD Harness")
            self.assertEqual(info["CFBundleExecutable"], "NeverD Harness")
            entry, = (app / "Contents/MacOS").iterdir()
            self.assertEqual(entry.name, info["CFBundleExecutable"])
            for alias in (build / "ndh-gui", stage / "bin/ndh-gui"):
                self.assertEqual(subprocess.call([alias, "two words"], cwd=source), 23)
            config = (app / "Contents/Resources/qt.conf").read_text()
            self.assertIn("QmlImports = Resources/qml", config)
            self.assertNotIn(str(build), config)


if __name__ == "__main__":
    unittest.main()
