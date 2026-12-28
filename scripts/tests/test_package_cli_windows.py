import os
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock
import zipfile

from scripts import package_cli as pack
from scripts.tests.legacy_windows_update import check_legacy_windows_update


X64 = 0x8664
ARM64 = 0xAA64


def write_pe(path: Path, machine: int, imports=(), delayed=()) -> Path:
    """Write a minimal PE32+ image with normal and delayed import tables."""
    data = bytearray(4096)
    data[:2] = b"MZ"
    struct.pack_into("<I", data, 0x3C, 0x80)
    data[0x80:0x84] = b"PE\0\0"
    struct.pack_into("<HH", data, 0x84, machine, 1)
    struct.pack_into("<H", data, 0x94, 240)
    optional = 0x98
    struct.pack_into("<H", data, optional, 0x20B)
    struct.pack_into("<Q", data, optional + 24, 0x140000000)
    struct.pack_into("<I", data, optional + 60, 0x200)
    struct.pack_into("<I", data, optional + 108, 16)
    section = optional + 240
    data[section:section + 8] = b".idata\0\0"
    struct.pack_into("<IIII", data, section + 8, 0xE00, 0x1000, 0xE00, 0x200)

    def offset(rva):
        return rva - 0x1000 + 0x200

    cursor = 0x1800
    for index, names, start, size, name_offset in (
            (1, imports, 0x1000, 20, 12),
            (13, delayed, 0x1400, 32, 4)):
        if not names:
            continue
        struct.pack_into("<II", data, optional + 112 + index * 8,
                         start, (len(names) + 1) * size)
        for number, name in enumerate(names):
            encoded = name.encode("ascii") + b"\0"
            data[offset(cursor):offset(cursor) + len(encoded)] = encoded
            descriptor = offset(start + number * size)
            if index == 13:
                struct.pack_into("<I", data, descriptor, 1)
            struct.pack_into("<I", data, descriptor + name_offset, cursor)
            cursor += len(encoded)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return path


class WindowsRuntimeTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.redist = self.root / "Visual Studio" / "VC" / "Redist" / "MSVC" / "14.52.0"
        self.runtime = {}
        for arch, machine in (("x64", X64), ("arm64", ARM64)):
            crt = self.redist / arch / "Microsoft.VC145.CRT"
            self.runtime[arch] = crt
            write_pe(crt / "vcruntime140.dll", machine, ["KERNEL32.dll"])
            write_pe(crt / "msvcp140.dll", machine,
                     ["VCRUNTIME140.dll", "api-ms-win-crt-runtime-l1-1-0.dll"])
            write_pe(crt / "msvcp140_1.dll", machine, ["MSVCP140.dll"])
            write_pe(crt / "concrt140.dll", machine, ["MSVCP140.dll"])
            write_pe(crt / "msvcp140_2.dll", machine, ["MSVCP140.dll"])
            if arch == "x64":
                write_pe(crt / "vcruntime140_1.dll", machine, ["VCRUNTIME140.dll"])
            write_pe(self.redist / arch / "Microsoft.VC145.OpenMP" / "vcomp140.dll",
                         machine, ["VCRUNTIME140.dll"])

    def make_cli(self, arch: str) -> Path:
        machine = X64 if arch == "x64" else ARM64
        prefix = self.root / ("build-" + arch)
        imports = ["neverd.dll", "KERNEL32.dll", "MSVCP140.dll", "VCRUNTIME140.dll"]
        if arch == "x64":
            imports.append("VCRUNTIME140_1.dll")
        write_pe(prefix / "bin" / "neverd.exe", machine, imports)
        write_pe(prefix / "bin" / "neverd.dll", machine, ["MSVCP140_1.dll"])
        return prefix

    def test_msvc_runtime_is_not_a_windows_system_library(self):
        names = ["msvcp140.dll", "msvcp140_1.dll", "msvcp140_2.dll",
                 "msvcp140_atomic_wait.dll", "msvcp140_codecvt_ids.dll",
                 "vcruntime140.dll", "vcruntime140_1.dll", "concrt140.dll",
                 "vcomp140.dll", "msvcr120.dll"]
        for name in names:
            for prefix in ("", "C:\\Windows\\System32\\", "C:/Windows/System32/"):
                with self.subTest(path=prefix + name):
                    self.assertFalse(pack.is_system_library(prefix + name.upper()))
        for name in ("kernel32.dll", "ntdll.dll", "msvcrt.dll", "ucrtbase.dll",
                     "api-ms-win-crt-runtime-l1-1-0.dll"):
            with self.subTest(system=name):
                self.assertTrue(pack.is_system_library("C:\\Windows\\System32\\" + name))

    def test_reads_normal_and_delayed_pe_imports_without_external_tools(self):
        binary = write_pe(self.root / "sample.exe", ARM64,
                          ["KERNEL32.dll", "MSVCP140.dll"], ["VCOMP140.DLL"])
        with mock.patch.object(pack.shutil, "which", return_value=None), \
                mock.patch.object(pack, "run_text", side_effect=AssertionError("external tool")):
            self.assertEqual(pack.pe_dependencies(binary),
                             ["KERNEL32.dll", "MSVCP140.dll", "VCOMP140.DLL"])
        self.assertEqual(pack.pe_machine(binary), ARM64)
        self.assertIsNone(pack.pe_machine(self.root / "missing.dll"))

    def test_rejects_truncated_pe_imports(self):
        binary = write_pe(self.root / "broken.exe", X64, ["MSVCP140.dll"])
        binary.write_bytes(binary.read_bytes()[:0x210])
        with self.assertRaisesRegex(ValueError, "truncated PE"):
            pack.pe_dependencies(binary)

    def test_resolution_skips_wrong_architecture_and_follows_transitive_imports(self):
        for arch, other, machine in (("arm64", "x64", ARM64), ("x64", "arm64", X64)):
            with self.subTest(arch=arch):
                binary = write_pe(
                    self.root / arch / "neverd.exe", machine,
                    ["MSVCP140.dll", "CONCRT140.dll"], ["VCOMP140.DLL"])
                runtime = pack.collect_runtime(
                    [binary], [], msvc_runtime_dirs=[
                        *pack.msvc_redist_directories(
                            [self.redist], pack.WINDOWS_PE_MACHINES["windows-" + other]),
                        *pack.msvc_redist_directories([self.redist], machine)])
                expected = {"msvcp140.dll", "vcruntime140.dll", "concrt140.dll", "vcomp140.dll"}
                self.assertEqual({path.name for path in runtime}, expected)
                for path in runtime:
                    self.assertEqual(pack.pe_machine(path), machine)
                    self.assertEqual(path.parent.parent.name, arch)

    def test_cli_archives_bundle_only_required_matching_runtime_dlls(self):
        for arch, other, machine in (("x64", "arm64", X64), ("arm64", "x64", ARM64)):
            with self.subTest(arch=arch):
                prefix = self.make_cli(arch)
                # A mismatched runtime already in the build tree must be replaced.
                shutil.copy2(self.runtime[other] / "msvcp140.dll",
                             prefix / "bin" / "MSVCP140.dll")
                write_pe(prefix / "bin" / "neverd-harness.exe", machine)
                write_pe(prefix / "bin" / "neverd-gui.exe", machine)
                write_pe(prefix / "bin" / "Qt6Core.dll", machine)
                (prefix / "signature").mkdir()
                (prefix / "signature" / "data").write_text("signature")
                write_pe(self.runtime[arch] / "Qt6Widgets.dll", machine)
                write_pe(self.runtime[arch] / "unrelated.dll", machine)
                output = self.root / ("dist-" + arch)
                with mock.patch.object(pack, "installed_msvc_runtime_dirs",
                                       side_effect=AssertionError("unexpected discovery")):
                    result = pack.main([
                        "--source", str(prefix), "--release-id", "test",
                        "--platform", "windows-" + arch, "--output", str(output),
                        "--msvc-runtime-dir", str(self.runtime[other]),
                        "--msvc-runtime-dir", str(self.runtime[arch])])
                self.assertEqual(result, 0)
                with zipfile.ZipFile(output / f"neverd-test-cli-windows-{arch}.zip") as archive:
                    names = archive.namelist()
                    files = {name.removeprefix("bin/"): archive.read(name)
                             for name in names if name.startswith("bin/") and not name.endswith("/")}
                expected = {"neverd.exe", "neverd.dll", "msvcp140.dll",
                            "msvcp140_1.dll", "vcruntime140.dll"}
                if arch == "x64":
                    expected.add("vcruntime140_1.dll")
                canonical = Path(pack.__file__).resolve().parents[1] / "resources/skills/neverd-cli"
                for document in canonical.rglob("*.md"):
                    skill = files.pop("skills/neverd-cli/" + document.relative_to(canonical).as_posix())
                    self.assertEqual(skill, document.read_bytes())
                self.assertEqual(set(files), expected)
                self.assertFalse(any("signature" in name.split("/") for name in names))
                for name, content in files.items():
                    machine_offset = struct.unpack_from("<I", content, 0x3C)[0] + 4
                    self.assertEqual(struct.unpack_from("<H", content, machine_offset)[0],
                                     machine, name)

    def test_legacy_windows_cli_update(self):
        for arch, machine in (("x64", X64), ("arm64", ARM64)):
            with self.subTest(arch=arch):
                prefix = self.make_cli(arch)
                write_pe(prefix / "bin/neverd-worker.exe", machine)
                archive = pack.package_cli(
                    source=prefix, release_id="1.2.3", output=self.root / "dist",
                    platform_id="windows-" + arch, msvc_runtime_dirs=[self.runtime[arch]])
                check_legacy_windows_update(self, archive, "WindowsCliZip")

    def test_preserves_runtime_already_in_source_package(self):
        prefix = self.make_cli("arm64")
        for name in ("msvcp140.dll", "msvcp140_1.dll", "vcruntime140.dll"):
            shutil.copy2(self.runtime["arm64"] / name, prefix / "bin" / name)
        payload = self.root / "payload"
        payload.mkdir()
        with mock.patch.object(pack, "installed_msvc_runtime_dirs",
                               side_effect=AssertionError("unexpected discovery")):
            pack.stage_payload(prefix, payload, "windows-arm64")
        self.assertEqual(
            (payload / "bin" / "msvcp140.dll").read_bytes(),
            (self.runtime["arm64"] / "msvcp140.dll").read_bytes())

    def test_missing_matching_runtime_fails_without_writing_archive(self):
        prefix = self.make_cli("arm64")
        output = self.root / "dist"
        with mock.patch.object(pack, "installed_msvc_runtime_dirs", return_value=[]):
            with self.assertRaisesRegex(SystemExit, "cannot find matching-architecture MSVC"):
                pack.package_cli(source=prefix, release_id="test", output=output,
                                 platform_id="windows-arm64",
                                 msvc_runtime_dirs=[self.runtime["x64"]])
        self.assertFalse(output.exists())

    def test_rejects_cli_for_different_target_architecture(self):
        prefix = self.make_cli("x64")
        with self.assertRaisesRegex(SystemExit, "expected 0xaa64 for windows-arm64"):
            pack.package_cli(source=prefix, release_id="test", output=self.root / "dist",
                             platform_id="windows-arm64")

    def test_direct_packaging_discovers_target_redist_from_environment(self):
        prefix = self.make_cli("arm64")
        with mock.patch.dict(os.environ, {"VCToolsRedistDir": str(self.redist)}, clear=True), \
                mock.patch.object(pack.platform, "system", return_value="Linux"):
            archive = pack.package_cli(source=prefix, release_id="test",
                                       output=self.root / "dist", platform_id="windows-arm64")
        with zipfile.ZipFile(archive) as zipped:
            content = zipped.read("bin/vcruntime140.dll")
        self.assertEqual(content, (self.runtime["arm64"] / "vcruntime140.dll").read_bytes())

    def test_windows_discovery_prefers_newest_installed_redist(self):
        programs = self.root / "Program Files"
        base = programs / "Microsoft Visual Studio" / "18" / "BuildTools" / "VC" / "Redist" / "MSVC"
        for version in ("14.9.0", "14.51.0", "14.52.0"):
            write_pe(base / version / "arm64" / "Microsoft.VC145.CRT" / "vcruntime140.dll",
                     ARM64)
            write_pe(base / version / "x64" / "Microsoft.VC145.CRT" / "vcruntime140.dll", X64)
        write_pe(base / "14.52.0" / "Debug_NonRedist" / "arm64" /
                 "Microsoft.VC145.DebugCRT" / "vcruntime140d.dll", ARM64)
        with mock.patch.dict(os.environ, {"ProgramFiles": str(programs)}, clear=True), \
                mock.patch.object(pack.platform, "system", return_value="Windows"):
            directories = pack.installed_msvc_runtime_dirs(ARM64)
        self.assertEqual(directories, [
            base / version / "arm64" / "Microsoft.VC145.CRT"
            for version in ("14.52.0", "14.51.0", "14.9.0")])

    @unittest.skipUnless(shutil.which("cmake"), "CMake is required")
    def test_cmake_passes_target_runtime_directories(self):
        repo = Path(__file__).resolve().parents[2]
        vs = self.redist.parents[3]
        compiler = vs / "VC" / "Tools" / "MSVC" / "14.52.0" / "bin" / "Hostx64" / "arm64" / "cl.exe"
        compiler.parent.mkdir(parents=True)
        compiler.write_text("")
        for arch, compiler_arch in (("arm64", "ARM64"), ("x64", "X64")):
            with self.subTest(arch=arch):
                source = self.root / ("cmake-" + arch)
                source.mkdir()
                build = source / "build"
                module = (repo / "cmake" / "NeverDCliPackaging.cmake").as_posix()
                (source / "CMakeLists.txt").write_text(
                    "cmake_minimum_required(VERSION 3.20)\n"
                    "project(Check NONE)\n"
                    "add_custom_target(neverd)\n"
                    "set(WIN32 TRUE)\nset(MSVC TRUE)\n"
                    "set(CMAKE_SYSTEM_PROCESSOR AMD64)\n"
                    f"set(CMAKE_CXX_COMPILER_ARCHITECTURE_ID {compiler_arch})\n"
                    f'set(CMAKE_CXX_COMPILER "{compiler.as_posix()}")\n'
                    f'set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS "{(self.runtime[arch] / "msvcp140.dll").as_posix()}")\n'
                    f'include("{module}")\n'
                    'file(WRITE "${CMAKE_BINARY_DIR}/result.txt" '
                    '"${_neverd_cli_platform}\\n${_neverd_cli_runtime_args}\\n")\n',
                    encoding="utf-8")
                env = os.environ.copy()
                env.pop("VCToolsRedistDir", None)
                result = subprocess.run(["cmake", "-S", str(source), "-B", str(build)],
                                        capture_output=True, text=True, env=env)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                platform_id, args = (build / "result.txt").read_text().splitlines()
                self.assertEqual(platform_id, "windows-" + arch)
                directories = args.split(";")[1::2]
                self.assertIn(self.runtime[arch].as_posix(), directories)
                self.assertIn((self.redist / arch / "Microsoft.VC145.OpenMP").as_posix(),
                              directories)
                other = "x64" if arch == "arm64" else "arm64"
                self.assertFalse(any(f"/{other}/" in directory for directory in directories))
                self.assertNotIn("file(INSTALL", (build / "cmake_install.cmake").read_text())


if __name__ == "__main__":
    unittest.main()
