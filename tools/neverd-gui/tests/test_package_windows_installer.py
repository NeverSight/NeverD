"""Build Windows installers with a small desktop payload; no full project build."""

import hashlib
import importlib.util
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
import zipfile

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO))
from scripts import generate_update_manifest

def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module

package = load("package_windows_installer", REPO / "tools/neverd-gui/package_windows_installer.py")
desktop = load("desktop_archive_fixture", Path(__file__).with_name("test_desktop_archives.py"))




class WindowsInstaller(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="neverd installer ")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.payload = self.root / "payload"
        self.output = self.root / "output"
        self.files = {
            "bin/neverd.exe": b"cli",
            "bin/neverd-gui.exe": b"gui",
            "bin/neverd-harness-gui.exe": b"harness",
            "bin/neverd-harness-tui.exe": b"tui",
            "bin/ndh-tui.cmd": b"alias",
            "bin/python313.dll": b"python",
            "bin/signature/pe/test.pat": b"signature",
            "bin/name $dollar.txt": b"escaped",
            "share/neverd/licenses/LICENSE": b"license",
            "README.txt": b"root",
        }
        for name, data in self.files.items():
            path = self.payload / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)

    def zip_payload(self, arch="x64"):
        archive = self.root / f"neverd-1.2.3-nightly.20270101-windows-{arch}.zip"
        with zipfile.ZipFile(archive, "w") as zipped:
            for name, data in self.files.items():
                zipped.writestr(name, data)
        return archive

    def test_release_names(self):
        for source, expected in (("x64", "x64"), ("x86_64", "x64"), ("AMD64", "x64"),
                                 ("arm64", "arm64"), ("aarch64", "arm64")):
            self.assertEqual(package.installer_name("3389.0.1-nightly.20270101", source),
                             f"neverd-3389.0.1-nightly.20270101-windows-{expected}-setup.exe")
        self.assertEqual(package.numeric_version("3389.0.1-nightly.20270101"), "3389.0.1.0")
        with self.assertRaises(ValueError):
            package.installer_name("1.2.3", "i686")
        with self.assertRaises(ValueError):
            package.installer_name('../1.2.3', "x64")

    def test_payload_and_manifest(self):
        (self.payload / "share/empty").mkdir()
        files, directories, size = package.collect(self.payload)
        script, manifest = package.generate_payload(self.payload, files, directories)
        self.assertEqual(size, sum(map(len, self.files.values())))
        self.assertEqual(set(manifest.splitlines()),
                         {f"F:{name}" for name in self.files} |
                         {f"D:{name}" for name in directories})
        self.assertIn("D:share/empty", manifest)
        self.assertIn('$INSTDIR\\bin\\signature\\pe', script)
        self.assertIn('"/oname=name $$dollar.txt"', script)

    def test_requires_full_desktop_payload(self):
        (self.payload / "bin/signature/pe/test.pat").unlink()
        with self.assertRaisesRegex(ValueError, "bin/signature"):
            package.collect(self.payload)
        (self.payload / "bin/signature/pe/test.pat").write_bytes(b"signature")
        (self.payload / "bin/neverd-gui.exe").unlink()
        with self.assertRaisesRegex(ValueError, "neverd-gui.exe"):
            package.collect(self.payload)

    def test_rejects_reserved_files_and_links(self):
        reserved = self.payload / "Uninstall.exe"
        reserved.write_bytes(b"conflict")
        with self.assertRaisesRegex(ValueError, "reserved"):
            package.collect(self.payload)
        reserved.unlink()
        if sys.platform != "win32":
            (self.payload / "bin/link").symlink_to("neverd.exe")
            with self.assertRaisesRegex(ValueError, "link"):
                package.collect(self.payload)

    def test_extracts_desktop_zip_and_rejects_unsafe_entries(self):
        destination = self.root / "extracted"
        package.extract_desktop(self.zip_payload(), destination)
        for name, data in self.files.items():
            self.assertEqual((destination / name).read_bytes(), data)
        for index, name in enumerate(("../outside", "/absolute", "C:/absolute", "bin\\..\\outside")):
            archive = self.root / f"bad-{index}.zip"
            with zipfile.ZipFile(archive, "w") as zipped:
                zipped.writestr(name, b"bad")
            with self.subTest(name=name), self.assertRaises(ValueError):
                package.extract_desktop(archive, self.root / f"bad-{index}")
        archive = self.root / "link.zip"
        info = zipfile.ZipInfo("bin/link")
        info.external_attr = (stat.S_IFLNK | 0o777) << 16
        with zipfile.ZipFile(archive, "w") as zipped:
            zipped.writestr(info, "neverd.exe")
        with self.assertRaisesRegex(ValueError, "symbolic link"):
            package.extract_desktop(archive, self.root / "link")

    def test_checksums_preserve_other_assets(self):
        self.output.mkdir()
        installer = self.output / "neverd-1.2.3-windows-x64-setup.exe"
        installer.write_bytes(b"first")
        sums = self.output / "SHA256SUMS"
        sums.write_text("abc  neverd-1.2.3-windows-x64.zip\n", encoding="utf-8")
        package.update_checksums(installer)
        installer.write_bytes(b"second")
        digest = package.update_checksums(installer)
        self.assertEqual(digest, hashlib.sha256(b"second").hexdigest())
        self.assertEqual(sums.read_text(encoding="utf-8"),
                         "abc  neverd-1.2.3-windows-x64.zip\n" + f"{digest}  {installer.name}\n")
        archive = self.zip_payload()
        named = self.root / "neverd-1.2.3-nightly.20270101-windows-x64-setup.exe"
        shutil.copyfile(installer, named)
        extra = generate_update_manifest.parse_asset(str(named), "")
        portable = generate_update_manifest.parse_asset(str(archive), "")
        self.assertEqual(extra["install_modes"], ["WindowsInstaller"])
        self.assertEqual(extra["sha256"], digest)
        self.assertEqual(portable["install_modes"], ["WindowsPortableZip"])

    @unittest.skipUnless(shutil.which("makensis"), "requires NSIS 3")
    def test_builds_both_architectures(self):
        for arch in ("x64", "arm64"):
            with self.subTest(arch=arch):
                archive = self.zip_payload(arch)
                original = archive.read_bytes()
                self.assertEqual(package.main([str(archive), "--output", str(self.output)]), 0)
                installer = self.output / f"neverd-1.2.3-nightly.20270101-windows-{arch}-setup.exe"
                self.assertEqual(installer.read_bytes()[:2], b"MZ")
                self.assertEqual(archive.read_bytes(), original)
                if shutil.which("7z") or shutil.which("7zz"):
                    seven = shutil.which("7z") or shutil.which("7zz")
                    listing = subprocess.check_output([seven, "l", str(installer)], text=True)
                    self.assertIn("Solid = +", listing)
                    self.assertRegex(listing, r"Method = LZMA")
                    extracted = self.root / f"7z-{arch}"
                    subprocess.run([seven, "x", "-y", f"-o{extracted}", str(installer)],
                                   check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                    for name, data in self.files.items():
                        self.assertEqual((extracted / name).read_bytes(), data)
                    self.assertEqual((extracted / "NeverD.ico").read_bytes(),
                                     (REPO / "tools/neverd-gui/resources/NeverD.ico").read_bytes())

    @unittest.skipUnless(shutil.which("makensis"), "requires NSIS 3")
    def test_builds_without_optional_harness(self):
        (self.payload / "bin/neverd-harness-gui.exe").unlink()
        installer = package.build_installer(root=self.payload, version="1.2.3", arch="x64",
                                            output=self.output)
        self.assertTrue(installer.is_file())

    @unittest.skipUnless(shutil.which("makensis") and shutil.which("cmake"), "requires NSIS 3 and CMake")
    def test_desktop_archive_target_builds_installer(self):
        fixture = desktop.DesktopArchives("test_windows_zip")
        fixture.setUp()
        fixture.default_windows_installer = True
        self.addCleanup(fixture.doCleanups)
        for compiler_arch, arch in (("x64", "x64"), ("ARM64", "arm64")):
            with self.subTest(arch=arch):
                fixture.build = fixture.root / arch
                fixture.dist = fixture.build / "dist"
                fixture.configure("Windows", f"-DCMAKE_CXX_COMPILER_ARCHITECTURE_ID={compiler_arch}",
                                  "-DNEVERD_RELEASE_ID=1.2.3-nightly.20270101")
                fixture.package("setup")
                tag = "x86_64" if arch == "x64" else "aarch64"
                self.assertTrue((fixture.dist / f"neverd-1.2.3-windows-{tag}.zip").is_file())
                installer = fixture.dist / f"neverd-1.2.3-nightly.20270101-windows-{arch}-setup.exe"
                self.assertTrue(installer.is_file())
                self.assertIn(hashlib.sha256(installer.read_bytes()).hexdigest(),
                              (fixture.dist / "SHA256SUMS").read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
