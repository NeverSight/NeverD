#!/usr/bin/env python3
"""Unit tests for scripts/package_cli.py."""

from __future__ import annotations

import re
import shutil
import subprocess
import tarfile
import tempfile
import unittest
from unittest import mock
import zipfile
from pathlib import Path

from scripts import package_cli as pack


def write_exe(path: Path, body: bytes = b"#!/bin/sh\necho neverd\n") -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(body)
    path.chmod(0o755)


class PackageCliTests(unittest.TestCase):
    def make_tree(self, root: Path) -> Path:
        prefix = root / "stage"
        write_exe(prefix / "bin" / "neverd")
        write_exe(prefix / "bin" / "neverd-harness")
        write_exe(prefix / "bin" / "neverd-gui")
        write_exe(prefix / "bin" / "neverd-harness-gui")
        (prefix / "bin" / "libneverd.dylib").write_bytes(b"engine")
        (prefix / "bin" / "QtCore.framework").mkdir(parents=True)
        (prefix / "bin" / "signature").mkdir()
        (prefix / "bin" / "signature" / "elf").mkdir()
        (prefix / "NeverD.app" / "Contents" / "MacOS").mkdir(parents=True)
        (prefix / "LICENSE").write_text("license\n", encoding="utf-8")
        (prefix / "README.md").write_text("readme\n", encoding="utf-8")
        return prefix

    def test_archive_names_match_cli_convention(self):
        self.assertEqual(
            pack.archive_name("3389.0.1", "linux-x86_64"),
            "neverd-3389.0.1-cli-linux-x86_64.tar.xz")
        self.assertEqual(
            pack.archive_name("3389.0.1-nightly.20261225", "macos-arm64"),
            "neverd-3389.0.1-nightly.20261225-cli-macos-arm64.tar.xz")
        self.assertEqual(
            pack.archive_name("3389.0.1", "windows-x64"),
            "neverd-3389.0.1-cli-windows-x64.zip")

    def test_packages_cli_tools_and_excludes_gui_qt_and_signatures(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            prefix = self.make_tree(root)
            output = root / "dist"
            output.mkdir()
            archive = pack.package_cli(
                source=prefix, release_id="3389.0.1", output=output,
                platform_id="linux-x86_64", verify=False)
            self.assertEqual(archive.name, "neverd-3389.0.1-cli-linux-x86_64.tar.xz")
            with tarfile.open(archive) as tar:
                names = set(tar.getnames())
            self.assertIn("neverd-3389.0.1-cli-linux-x86_64/bin/neverd", names)
            self.assertNotIn("neverd-3389.0.1-cli-linux-x86_64/bin/neverd-harness", names)
            self.assertIn("neverd-3389.0.1-cli-linux-x86_64/LICENSE", names)
            self.assertFalse(any("neverd-gui" in name for name in names))
            self.assertFalse(any("NeverD.app" in name for name in names))
            self.assertFalse(any("signature" in name.split("/") for name in names))
            self.assertFalse(any("QtCore" in name for name in names))
            digest = pack.sha256_file(archive)
            self.assertIn(f"{digest}  {archive.name}",
                          (output / "SHA256SUMS").read_text(encoding="utf-8"))

    def test_windows_zip_uses_single_toplevel_directory(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            prefix = root / "win"
            write_exe(prefix / "bin" / "neverd.exe", b"MZ")
            write_exe(prefix / "bin" / "neverd-gui.exe", b"MZ")
            output = root / "dist"
            output.mkdir()
            archive = pack.package_cli(
                source=prefix, release_id="3389.0.1", output=output,
                platform_id="windows-arm64", verify=False)
            with zipfile.ZipFile(archive) as zipped:
                names = zipped.namelist()
            self.assertTrue(all(name.startswith("neverd-3389.0.1-cli-windows-arm64/")
                                for name in names))
            self.assertIn("neverd-3389.0.1-cli-windows-arm64/bin/neverd.exe", names)
            self.assertFalse(any(name.endswith("neverd-gui.exe") for name in names))

    def test_staging_keeps_payload_and_filters_without_unused_source_probes(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            prefix = root / "stage"
            bin_dir = prefix / "bin"
            bin_dir.mkdir(parents=True)
            for name in ("neverd.exe", "libsample.dll", "libsample.so",
                         "libsample.dylib", "QtCore.dll", "unrelated.txt"):
                (bin_dir / name).write_bytes(b"ordinary fixture")
            for name in ("sdk", "licenses", "plugins"):
                (bin_dir / name).mkdir()
                (bin_dir / name / "marker").write_text(name)
            payload = root / "payload"
            payload.mkdir()
            with mock.patch.object(pack, "magic", wraps=pack.magic) as probe:
                pack.stage_payload(prefix, payload, "windows-x64")
            files = {p.relative_to(payload / "bin").as_posix()
                     for p in (payload / "bin").rglob("*") if p.is_file()}
            self.assertEqual(files, {"neverd.exe", "libsample.dll", "libsample.so",
                                     "libsample.dylib", "sdk/marker", "licenses/marker",
                                     "skills/neverd-cli/SKILL.md",
                                     "skills/neverd-cli/references/feature-map.md",
                                     "skills/neverd-cli/references/local-workflows.md"})
            for call in probe.call_args_list:
                self.assertNotEqual(call.args[0].parent, bin_dir)

    def test_all_cli_targets_exclude_harness_and_qt_network(self):
        excluded = ("neverd-harness", "neverd-harness.exe", "ndh", "ndh.exe",
                    "ndh.cmd", "QtNetwork.framework", "QtNetwork",
                    "libQt6Network.so", "Qt6Network.dll",
                    "neverd-wasm", "neverd-cil", "neverd-bytecode",
                    "neverd-bytecode-observe", "neverd-process-probe",
                    "neverd-sbf-corpus", "neverd-wasm.exe", "neverd-cil.exe",
                    "neverd-bytecode.exe", "neverd-bytecode-observe.exe",
                    "neverd-process-probe.exe", "neverd-sbf-corpus.exe")
        for platform_id in ("linux-x86_64", "linux-arm64", "macos-arm64",
                            "windows-x64", "windows-arm64"):
            with self.subTest(platform_id=platform_id), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                source = root / "stage" / "bin"
                source.mkdir(parents=True)
                cli = "neverd.exe" if platform_id.startswith("windows-") else "neverd"
                write_exe(source / cli)
                for name in excluded:
                    if name.endswith(".framework"):
                        (source / name).mkdir()
                    else:
                        write_exe(source / name)
                write_exe(source / "nd")
                write_exe(source / "nd.cmd")
                payload = root / "payload"
                payload.mkdir()
                pack.stage_payload(source.parent, payload, platform_id)
                names = {path.name for path in (payload / "bin").iterdir()}
                self.assertTrue({cli, "nd", "nd.cmd"} <= names)
                self.assertFalse(names.intersection(excluded), names)
                # Verify package contents without executing a foreign-target fixture.
                with mock.patch.object(pack.os, "access", return_value=False):
                    pack.verify_standalone(payload, platform_id)

    def test_skill_local_references_exist(self):
        bundle = Path(pack.__file__).resolve().parents[1] / "resources/skills/neverd-cli"
        entry = (bundle / "SKILL.md").read_text(encoding="utf-8")
        links = re.findall(r"\]\((references/[^)]+)\)", entry)
        self.assertTrue(links)
        for link in links:
            self.assertTrue((bundle / link).is_file(), link)
        self.assertEqual(set(links), {p.relative_to(bundle).as_posix()
                                      for p in (bundle / "references").glob("*.md")})

    def test_skill_is_self_contained(self):
        bundle = Path(pack.__file__).resolve().parents[1] / "resources/skills/neverd-cli"
        for document in bundle.rglob("*.md"):
            with self.subTest(document=document.relative_to(bundle)):
                content = document.read_text(encoding="utf-8")
                self.assertNotRegex(content, r"https?://|github\.com")
                for target in re.findall(r"\]\(([^)]+)\)", content):
                    local = (document.parent / target.split("#", 1)[0]).resolve()
                    self.assertTrue(local.is_relative_to(bundle.resolve()), target)
                    self.assertTrue(local.is_file(), target)

    def test_all_cli_archives_contain_the_skill(self):
        relative = Path("skills/neverd-cli")
        canonical = Path(pack.__file__).resolve().parents[1] / "resources" / relative
        expected = {p.relative_to(canonical): p.read_bytes()
                    for p in canonical.rglob("*.md")}
        self.assertIn(Path("SKILL.md"), expected)
        self.assertIn(Path("references/feature-map.md"), expected)
        self.assertIn(Path("references/local-workflows.md"), expected)
        for platform_id in ("linux-x86_64", "linux-arm64", "macos-arm64",
                            "windows-x64", "windows-arm64"):
            for staged in ("none", "complete", "legacy"):
                with self.subTest(platform=platform_id, staged=staged), \
                        tempfile.TemporaryDirectory() as directory:
                    root = Path(directory)
                    prefix = root / "stage"
                    cli = "neverd.exe" if platform_id.startswith("windows-") else "neverd"
                    write_exe(prefix / "bin" / cli)
                    content = expected.copy()
                    if staged != "none":
                        skill = prefix / "bin" / relative
                        skill.mkdir(parents=True)
                        if staged == "complete":
                            content = {p: data + b"\n<!-- staged version -->\n"
                                       for p, data in expected.items()}
                            for path, data in content.items():
                                destination = skill / path
                                destination.parent.mkdir(parents=True, exist_ok=True)
                                destination.write_bytes(data)
                        else:
                            (skill / "SKILL.md").write_bytes(b"legacy entrypoint")
                    archive = pack.package_cli(source=prefix, release_id="test",
                                               output=root / "dist", platform_id=platform_id,
                                               verify=False)
                    member = f"{pack.payload_root_name('test', platform_id)}/bin/{relative.as_posix()}"
                    if platform_id.startswith("windows-"):
                        with zipfile.ZipFile(archive) as zipped:
                            for path, data in content.items():
                                self.assertEqual(zipped.read(f"{member}/{path.as_posix()}"), data)
                    else:
                        with tarfile.open(archive) as tar:
                            for path, data in content.items():
                                self.assertEqual(tar.extractfile(f"{member}/{path.as_posix()}").read(), data)

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("ninja")
                         and (shutil.which("cc") or shutil.which("cl")),
                         "CMake, Ninja and a C compiler are required")
    def test_cmake_build_and_install_skill(self):
        repo = Path(pack.__file__).resolve().parents[1]
        relative = Path("skills/neverd-cli/SKILL.md")
        expected = (repo / "resources" / relative).read_bytes()
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            module = root / "cmake/NeverDCliSkill.cmake"
            module.parent.mkdir()
            shutil.copy2(repo / "cmake/NeverDCliSkill.cmake", module)
            skill = root / "resources" / relative
            shutil.copytree((repo / "resources" / relative).parent, skill.parent)
            reference = skill.parent / "references/feature-map.md"
            expected_reference = reference.read_bytes()
            (root / "main.c").write_text("int main(void) { return 0; }\n")
            (root / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.20)\n"
                "project(SkillFixture C)\n"
                'set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")\n'
                "add_executable(neverd main.c)\n"
                "include(cmake/NeverDCliSkill.cmake)\n"
                "neverd_stage_cli_skill(neverd)\n"
                "install(TARGETS neverd RUNTIME DESTINATION bin)\n"
                "neverd_install_cli_skill()\n")

            def cmake(*args):
                result = subprocess.run(["cmake", *map(str, args)],
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

            for generator, config_dir in (("Ninja", ""), ("Ninja Multi-Config", "Release")):
                with self.subTest(generator=generator):
                    build = root / ("build-" + generator.replace(" ", "-"))
                    install = root / ("install-" + generator.replace(" ", "-"))
                    skill.write_bytes(expected)
                    reference.write_bytes(expected_reference)
                    cmake("-S", root, "-B", build, "-G", generator)
                    cmake("--build", build, "--config", "Release", "--target", "neverd")
                    staged = build / "bin" / config_dir / relative
                    self.assertEqual(staged.read_bytes(), expected)
                    staged_reference = staged.parent / "references/feature-map.md"
                    self.assertEqual(staged_reference.read_bytes(), expected_reference)
                    changed = expected + b"\n<!-- updated -->\n"
                    skill.write_bytes(changed)
                    reference.write_bytes(changed)
                    cmake("--build", build, "--config", "Release", "--target", "neverd")
                    self.assertEqual(staged.read_bytes(), changed)
                    self.assertEqual(staged_reference.read_bytes(), changed)
                    staged.unlink()
                    staged_reference.unlink()
                    cmake("--build", build, "--config", "Release", "--target", "neverd")
                    self.assertEqual(staged.read_bytes(), changed)
                    cmake("--install", build, "--config", "Release", "--prefix", install)
                    self.assertEqual((install / "bin" / relative).read_bytes(), changed)
                    self.assertEqual(staged_reference.read_bytes(), changed)
                    self.assertEqual((install / "bin" / relative.parent / "references/feature-map.md").read_bytes(), changed)

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("ninja"),
                         "CMake and Ninja are required")
    def test_developer_tools_excluded_only_from_default_product_build(self):
        repo = Path(pack.__file__).resolve().parents[1]
        dev_tools = ("neverd-bytecode", "neverd-wasm", "neverd-cil", "neverd-sbf-corpus")
        regular_tools = ("neverd-bench", "neverd-plugin-host", "neverd", "neverd-sigmaker")
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "tools").mkdir()
            shutil.copy2(repo / "tools/CMakeLists.txt", root / "tools/CMakeLists.txt")
            (root / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.20)\n"
                "project(ToolScope NONE)\n"
                "add_subdirectory(tools)\n")
            for tool in (*regular_tools, *dev_tools):
                subdir = root / "tools" / tool
                subdir.mkdir()
                (subdir / "CMakeLists.txt").write_text(
                    f'add_custom_target({tool} ALL COMMAND "${{CMAKE_COMMAND}}" '
                    f'-E touch "${{CMAKE_BINARY_DIR}}/{tool}.built")\n')
            for relative in ("tools/common/transport", "tools/common/reading",
                             "lib/plugin", "lib/tools"):
                subdir = root / relative
                subdir.mkdir(parents=True)
                (subdir / "CMakeLists.txt").write_text("")

            def cmake(*args):
                result = subprocess.run(["cmake", *map(str, args)],
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

            for name, options, expect_dev in (
                ("product", ["-DBUILD_TESTING=OFF", "-DNEVERD_BUILD_TESTS=OFF"], False),
                ("ctest", ["-DBUILD_TESTING=ON"], True),
                ("legacy-tests", ["-DNEVERD_BUILD_TESTS=ON"], True),
            ):
                with self.subTest(configuration=name):
                    build = root / name
                    cmake("-S", root, "-B", build, "-G", "Ninja", *options)
                    cmake("--build", build)
                    self.assertTrue(all((build / f"{tool}.built").is_file()
                                        for tool in regular_tools))
                    self.assertEqual({tool for tool in dev_tools
                                      if (build / f"{tool}.built").is_file()},
                                     set(dev_tools) if expect_dev else set())
                    for tool in dev_tools:
                        cmake("--build", build, "--target", tool)
                        self.assertTrue((build / f"{tool}.built").is_file())

    def test_verify_rejects_harness_aliases_and_qt_network(self):
        with tempfile.TemporaryDirectory() as directory:
            payload = Path(directory) / "payload"
            binary = payload / "bin" / "neverd"
            write_exe(binary)
            for name in ("neverd-harness", "neverd-harness.exe", "ndh", "ndh.exe",
                         "ndh.cmd", "QtNetwork", "QtNetwork.framework"):
                with self.subTest(name=name):
                    path = binary.parent / name
                    write_exe(path)
                    with self.assertRaises(SystemExit):
                        pack.verify_standalone(payload, "linux-x86_64")
                    path.unlink()

    def test_verify_rejects_macos_qt_network_dependency(self):
        with tempfile.TemporaryDirectory() as directory:
            payload = Path(directory) / "payload"
            write_exe(payload / "bin" / "neverd")
            with mock.patch.object(pack, "is_macho", return_value=True), \
                    mock.patch.object(pack, "macho_dependencies", return_value=[
                        "@rpath/QtNetwork.framework/Versions/A/QtNetwork"]):
                with self.assertRaisesRegex(SystemExit, "still links Qt"):
                    pack.verify_standalone(payload, "macos-arm64")

    def test_find_prefix_accepts_build_bin_and_install_trees(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            prefix = self.make_tree(root)
            self.assertEqual(pack.find_prefix(prefix), prefix.resolve())
            self.assertEqual(pack.find_prefix(prefix / "bin"), prefix.resolve())

    def test_verify_rejects_missing_cli_and_bundled_signatures(self):
        with tempfile.TemporaryDirectory() as directory:
            payload = Path(directory) / "payload"
            (payload / "bin").mkdir(parents=True)
            with self.assertRaises(SystemExit):
                pack.verify_standalone(payload, "linux-x86_64")
            write_exe(payload / "bin" / "neverd")
            (payload / "signature").mkdir()
            with self.assertRaises(SystemExit):
                pack.verify_standalone(payload, "linux-x86_64")


def write_elf(path: Path, machine: int = 62) -> None:
    """Write a minimal ELF64 little-endian header with the given e_machine."""
    header = bytearray(64)
    header[:4] = b"\x7fELF"
    header[4] = 2  # ELFCLASS64
    header[5] = 1  # ELFDATA2LSB
    header[6] = 1
    header[16:18] = (3).to_bytes(2, "little")  # ET_DYN
    header[18:20] = machine.to_bytes(2, "little")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(header))


READELF_LIBNEVERD = """
Dynamic section at offset 0x100 contains 3 entries:
  Tag        Type                         Name/Value
 0x0000000000000001 (NEEDED)             Shared library: [libpython3.12.so.1.0]
 0x0000000000000001 (NEEDED)             Shared library: [libc.so.6]
 0x000000000000001d (RUNPATH)            Library runpath: [$ORIGIN]
"""


class LinuxDependencyTests(unittest.TestCase):
    def test_system_library_check_keeps_libpython(self):
        for path in ("/usr/lib/x86_64-linux-gnu/libpython3.12.so.1.0",
                     "/lib/aarch64-linux-gnu/libpython3.12.so.1.0",
                     "/usr/lib/libpython3.13.so.1.0",
                     "/usr/lib/libpython3.12.so",
                     "C:\\Windows\\System32\\python312.dll",
                     "/Library/Frameworks/Python.framework/Versions/3.12/Python"):
            with self.subTest(path=path):
                self.assertFalse(pack.is_system_library(path))
        for path in ("/lib/x86_64-linux-gnu/libc.so.6",
                     "/usr/lib/x86_64-linux-gnu/libstdc++.so.6",
                     "/lib/aarch64-linux-gnu/libm.so.6",
                     "/lib64/ld-linux-x86-64.so.2",
                     "libc.so.6",
                     "libm.so.6",
                     "C:\\Windows\\System32\\kernel32.dll",
                     "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation",
                     "/usr/lib/libSystem.B.dylib"):
            with self.subTest(path=path):
                self.assertTrue(pack.is_system_library(path))

    def test_elf_dependencies_use_readelf_when_ldd_cannot_inspect_binary(self):
        with tempfile.TemporaryDirectory() as directory:
            library = Path(directory) / "libneverd.so"
            write_elf(library, machine=183)

            def fake_run(command):
                if command[0] == "ldd":
                    return "\tnot a dynamic executable\n"
                if Path(command[0]).name in ("readelf", "llvm-readelf"):
                    return READELF_LIBNEVERD
                return ""

            with mock.patch.object(pack, "run_text", side_effect=fake_run), \
                    mock.patch.object(pack.shutil, "which", side_effect=lambda name: "/usr/bin/" + name):
                self.assertEqual(pack.elf_dependencies(library),
                                 ["libpython3.12.so.1.0", "libc.so.6"])
                self.assertEqual(pack.ldd_dependencies(library), [])

    def test_collect_runtime_bundles_cross_arch_libpython_from_search_dirs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            staged_bin = root / "payload" / "bin"
            build_lib = root / "build" / "lib"
            host_lib = root / "host"
            write_elf(staged_bin / "libneverd.so", machine=183)
            write_elf(build_lib / "libpython3.12.so.1.0", machine=183)
            # A host-architecture library with the same name must not be picked.
            write_elf(host_lib / "libpython3.12.so.1.0", machine=62)

            def fake_run(command):
                if command[0] == "ldd":
                    return "\tnot a dynamic executable\n"
                if Path(command[0]).name in ("readelf", "llvm-readelf"):
                    if Path(command[-1]).name == "libneverd.so":
                        return READELF_LIBNEVERD
                    return "Dynamic section at offset 0x100 contains 0 entries:\n"
                return ""

            with mock.patch.object(pack, "run_text", side_effect=fake_run), \
                    mock.patch.object(pack.shutil, "which", side_effect=lambda name: "/usr/bin/" + name), \
                    mock.patch.object(pack, "elf_host_machine", return_value=62):
                runtime = pack.collect_runtime(
                    [staged_bin / "libneverd.so"], [host_lib, build_lib])
            self.assertEqual(runtime, [build_lib / "libpython3.12.so.1.0"])
            self.assertEqual(pack.elf_identity(runtime[0]), (2, 183))

    def test_collect_runtime_bundles_system_libpython_for_native_arch(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            write_elf(root / "bin" / "libneverd.so", machine=62)
            system_python = root / "usr" / "lib" / "libpython3.12.so.1.0"
            write_elf(system_python, machine=62)

            def fake_run(command):
                if command[0] == "ldd":
                    return ("\tlibpython3.12.so.1.0 => " + str(system_python) + " (0x0)\n"
                            "\tlibc.so.6 => /lib/x86_64-linux-gnu/libc.so.6 (0x0)\n")
                return ""

            # readelf unavailable: fall back to the sonames reported by ldd.
            with mock.patch.object(pack, "run_text", side_effect=fake_run), \
                    mock.patch.object(pack.shutil, "which", return_value=None), \
                    mock.patch.object(pack, "elf_host_machine", return_value=62):
                self.assertEqual(pack.elf_dependencies(root / "bin" / "libneverd.so"),
                                 ["libpython3.12.so.1.0", "libc.so.6"])
                runtime = pack.collect_runtime([root / "bin" / "libneverd.so"], [])
            self.assertEqual(runtime, [system_python])

    def test_pruning_resolves_reachable_paths_at_most_once(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            reachable = {root / f"libused{i}.so" for i in range(12)}
            unused = {root / f"libunused{i}.so" for i in range(24)}
            for path in reachable | unused:
                write_elf(path)
            original_resolve = Path.resolve
            with mock.patch.object(pack, "collect_runtime", return_value=sorted(reachable)), \
                    mock.patch.object(Path, "resolve", autospec=True,
                                      side_effect=original_resolve) as resolve:
                pack.prune_unreachable_linux_libraries(root, [])
            self.assertEqual(set(root.iterdir()), reachable)
            for path in reachable:
                self.assertEqual(sum(call.args[0] == path for call in resolve.call_args_list), 1)

    def test_linux_staging_drops_unused_icu_and_harness_but_keeps_libpython(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            build_bin = root / "build" / "bin"
            for name in ("neverd", "neverd-mcp", "neverd-harness", "ndh"):
                write_elf(build_bin / name, machine=62)
            for name in ("libneverd.so", "libicudata.so.73.2", "libicuuc.so.73.2",
                         "libicui18n.so.73.2"):
                write_elf(build_bin / name, machine=62)
            needed = {
                "neverd": ["libneverd.so", "libc.so.6"],
                "neverd-mcp": ["libneverd.so", "libc.so.6"],
                "libneverd.so": ["libpython3.12.so.1.0", "libc.so.6"],
            }

            def fake_run(command):
                if Path(command[0]).name in ("readelf", "llvm-readelf"):
                    names = needed.get(Path(command[-1]).name, [])
                    return "Dynamic section at offset 0x100 contains 1 entries:\n" + "".join(
                        f" 0x0000000000000001 (NEEDED)             Shared library: [{n}]\n"
                        for n in names)
                return ""

            # libpython is only available from the system library directory.
            system_lib = root / "usr-lib"
            write_elf(system_lib / "libpython3.12.so.1.0", machine=62)
            original_search_dirs = pack.elf_search_dirs

            def search_dirs(owner, search):
                return [*original_search_dirs(owner, search), system_lib]

            payload = root / "payload"
            payload.mkdir()
            with mock.patch.object(pack, "run_text", side_effect=fake_run), \
                    mock.patch.object(pack.shutil, "which",
                                      side_effect=lambda name: "/usr/bin/readelf" if "readelf" in name else None), \
                    mock.patch.object(pack, "elf_search_dirs", side_effect=search_dirs):
                pack.stage_payload(build_bin.parent, payload, "linux-x86_64")
            names = {path.name for path in (payload / "bin").iterdir()}
            self.assertIn("libneverd.so", names)
            self.assertIn("libpython3.12.so.1.0", names)
            self.assertFalse({n for n in names if "icu" in n}, names)
            self.assertFalse(names & {"neverd-harness", "ndh"}, names)


if __name__ == "__main__":
    unittest.main()
