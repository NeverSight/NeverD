#!/usr/bin/env python3
"""Unit tests for scripts/package_cli.py."""

from __future__ import annotations

import re
import shutil
import struct
import subprocess
import sys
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

    def test_windows_zip_places_bin_at_the_root(self):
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
            self.assertEqual({name.split("/")[0] for name in names},
                             {"bin", "LICENSE", "NOTICE", "README.md"})
            self.assertIn("bin/neverd.exe", names)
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
                                     "skills/neverd-cli/references/local-workflows.md",
                                     "skills/neverd-cli/references/language-recovery.md",
                                     "skills/neverd-cli/references/offline-web.md"})
            for call in probe.call_args_list:
                self.assertNotEqual(call.args[0].parent, bin_dir)

    def build_macos_python_images(self, root, universal, helper):
        compiler = shutil.which("cc") or shutil.which("clang")
        self.assertTrue(compiler, "a C compiler is required to build the Mach-O fixture")
        source = root / "empty.c"
        source.write_text("int neverd_cli_python_fixture(void) { return 0; }\n", encoding="utf-8")
        built = subprocess.run(
            [compiler, "-arch", "arm64", "-arch", "x86_64", "-dynamiclib",
             str(source), "-o", str(universal)],
            capture_output=True, text=True)
        self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
        intel_only = subprocess.run(
            [compiler, "-arch", "x86_64", "-dynamiclib", str(source), "-o", str(helper)],
            capture_output=True, text=True)
        self.assertEqual(intel_only.returncode, 0, intel_only.stdout + intel_only.stderr)

    def test_macos_cli_python_runtime_drops_tcl_tk_and_keeps_arm64(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            framework = root / "Python.framework" / "Versions" / "3.13"
            tcl = framework / "Frameworks" / "Tcl.framework"
            tk = framework / "Frameworks" / "Tk.framework"
            tcl.mkdir(parents=True)
            tk.mkdir(parents=True)
            (tcl / "tclConfig.sh").write_text("unused\n", encoding="utf-8")
            (tk / "tkConfig.sh").write_text("unused\n", encoding="utf-8")
            dynload = framework / "lib" / "python3.13" / "lib-dynload"
            dynload.mkdir(parents=True)
            (dynload / "_tkinter.cpython-313-darwin.so").write_bytes(b"tkinter")
            (framework / "Python").write_bytes(b"python")
            universal = framework / "lib" / "libssl.3.dylib"
            intel = framework / "bin"
            intel.mkdir()
            helper = intel / "python3.13-intel64"
            if sys.platform == "darwin":
                self.build_macos_python_images(root, universal, helper)
            else:
                # Keep the real copy, filtering and replacement logic. Only
                # Apple's binary tools are unavailable on these hosts.
                universal.write_bytes(b"universal")
                helper.write_bytes(b"intel")

            if sys.platform != "win32":
                (intel / "python3-intel64").symlink_to(helper.name)

            destination = root / "payload" / "bin"
            destination.mkdir(parents=True)
            pack.copy_python_runtime(destination, [framework / "Python"])
            copied = destination / "Python.framework"
            image = copied / "Versions/3.13/lib" / universal.name
            if sys.platform == "darwin":
                pack.thin_macos_python_runtime(copied, "arm64")
                self.assertEqual(subprocess.check_output(
                    ["lipo", "-archs", str(image)], text=True).split(), ["arm64"])
            else:
                def slices(path):
                    return {universal.name: ["arm64", "x86_64"],
                            helper.name: ["x86_64"]}.get(path.name, [])

                def thin(command, **kwargs):
                    self.assertEqual(command, ["lipo", "-thin", "arm64", str(image),
                                               "-output", str(image) + ".thin"])
                    Path(command[-1]).write_bytes(b"arm64")

                with mock.patch.object(pack.shutil, "which", return_value="lipo"), \
                        mock.patch.object(pack, "macos_architectures", side_effect=slices), \
                        mock.patch.object(pack.subprocess, "run", side_effect=thin):
                    pack.thin_macos_python_runtime(copied, "arm64")
                self.assertEqual(image.read_bytes(), b"arm64")


            self.assertFalse((copied / "Versions/3.13/Frameworks/Tcl.framework").exists())
            self.assertFalse((copied / "Versions/3.13/Frameworks/Tk.framework").exists())
            self.assertFalse((copied / "Versions/3.13/lib/python3.13/lib-dynload/_tkinter.cpython-313-darwin.so").exists())
            self.assertFalse((copied / "Versions/3.13/bin/python3.13-intel64").exists())
            link = copied / "Versions/3.13/bin/python3-intel64"
            self.assertFalse(link.exists() or link.is_symlink())
            self.assertTrue((copied / "Versions/3.13/Python").is_file())

    def test_verify_rejects_unused_macos_python_gui_runtime(self):
        with tempfile.TemporaryDirectory() as directory:
            payload = Path(directory) / "payload"
            write_exe(payload / "bin" / "neverd")
            tcl = payload / "bin" / "Python.framework" / "Tcl.framework"
            tcl.mkdir(parents=True)
            with mock.patch.object(pack.os, "access", return_value=False):
                with self.assertRaisesRegex(SystemExit, "unused Python GUI runtime"):
                    pack.verify_standalone(payload, "macos-arm64")

    def test_cli_keeps_desktop_python_runtime_with_the_processor(self):
        for platform, folder, files in (
                ("windows-x64", "bin", ("python312.dll", "python312.zip",
                                        "python312._pth", "_ctypes.pyd")),
                ("linux-x86_64", "lib", ("python/lib/python3.12/encodings/__init__.py",
                                         "python/lib/python3.12/lib-dynload/_ctypes.so"))):
            with self.subTest(platform=platform), tempfile.TemporaryDirectory() as directory:
                prefix = Path(directory) / "stage"
                cli = Path(directory) / "cli"
                write_exe(prefix / "bin" / ("neverd.exe" if folder == "bin" else "neverd"))
                license = Path("share/neverd/licenses/CPython/LICENSE.txt")
                write_exe(prefix / license)
                files += ("plugins/architectures/zenella/zenella.py",
                          "sdk/python/neverd_plugin/__init__.py")
                for name in (*files, "other.zip", "other._pth"):
                    write_exe(prefix / folder / name)
                pack.stage_payload(prefix, cli, platform)
                for name in files:
                    self.assertTrue((cli / "bin" / name).is_file(), name)
                self.assertTrue((cli / license).is_file())
                self.assertFalse((cli / "bin/other.zip").exists())
                self.assertFalse((cli / "bin/other._pth").exists())

    def test_cli_relocates_only_the_bundled_processor_with_the_sdk(self):
        for folder in ("bin", "lib", "lib64", "NeverD.app/Contents/Resources"):
            with self.subTest(folder=folder), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                resources = root / "install" / folder
                files = ("sdk/python/neverd_plugin/__init__.py",
                         "plugins/architectures/zenella/zenella.py",
                         "plugins/architectures/zenella/decoder/zenella_core.py",
                         "plugins/architectures/zenella/LICENSE")
                for relative in (*files, "plugins/architectures/unregistered.py",
                                 "plugins/architectures/zenella/__pycache__/old.pyc"):
                    path = resources / relative
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_text(relative)
                pack.copy_python_support(root / "install", root / "cli")
                target = root / "cli/bin"
                self.assertEqual({p.relative_to(target).as_posix() for p in target.rglob("*")
                                  if p.is_file()}, set(files))

    def test_cli_packages_keep_available_services_but_not_retired_programs(self):
        services = ("neverd-worker", "neverd-mcp", "neverd-web-mcp", "neverd-plugin-host")
        excluded = ("neverd-harness", "ndh", "neverd-wasm", "neverd-cil",
                    "neverd-bytecode", "neverd-bytecode-observe", "neverd-process-probe",
                    "neverd-sigmaker", "neverd-bench", "neverd-sbf-corpus")
        for platform_id in ("linux-x86_64", "linux-arm64", "macos-arm64",
                            "windows-x64", "windows-arm64"):
            windows = platform_id.startswith("windows-")
            suffix = ".exe" if windows else ""
            alias = "nd.cmd" if windows else "nd"
            for available in ((), services[:1], services):
                with self.subTest(platform=platform_id, services=available), \
                        tempfile.TemporaryDirectory() as directory:
                    root = Path(directory)
                    source = root / "stage" / "bin"
                    expected = {name + suffix for name in ("neverd", *available)} | {alias}
                    if platform_id.startswith("linux-"):
                        expected.add("neverd-cli")
                    for name in expected:
                        write_exe(source / name)
                    for name in excluded:
                        write_exe(source / (name + suffix))
                    for name in ("ndh.cmd", "QtNetwork", "libQt6Network.so", "Qt6Network.dll"):
                        write_exe(source / name)
                    (source / "QtNetwork.framework").mkdir()
                    payload = root / "payload"
                    pack.stage_payload(source.parent, payload, platform_id)
                    names = {p.name for p in (payload / "bin").iterdir()}
                    self.assertEqual(names, expected | {"skills"})
                    # Do not execute a simulated foreign-target program.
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
                self.assertNotRegex(content, r"\b(?:docs|unittests|tools/neverd|lib/sdk|include/neverd)/|CMakeLists\.txt")
                self.assertNotRegex(content, r"\bneverd-(?:bench|bytecode|cil|process-probe|sigmaker|wasm)\b")
                for target in re.findall(r"\]\(([^)]+)\)", content):
                    local = (document.parent / target.split("#", 1)[0]).resolve()
                    self.assertTrue(local.is_relative_to(bundle.resolve()), target)
                    self.assertTrue(local.is_file(), target)

    def test_packaged_skill_routes_to_the_main_executable(self):
        refs = (Path(pack.__file__).resolve().parents[1] /
                "resources/skills/neverd-cli/references")
        for name, commands in (
            ("language-recovery", ("java", "python", "lua", "mobile", "wasm", "cil", "bytecode")),
            ("offline-web", ("web capabilities", "web packages", "web source", "web map")),
            ("local-workflows", ("sigmaker --verify", "identify", "objdump", "funcs",
                                 "decompile", "isa", "ir")),
        ):
            content = (refs / f"{name}.md").read_text(encoding="utf-8")
            for command in commands:
                self.assertIn("neverd " + command, content)

    def test_all_cli_archives_contain_the_skill(self):
        relative = Path("skills/neverd-cli")
        canonical = Path(pack.__file__).resolve().parents[1] / "resources" / relative
        expected = {p.relative_to(canonical): p.read_bytes()
                    for p in canonical.rglob("*.md")}
        self.assertIn(Path("SKILL.md"), expected)
        self.assertIn(Path("references/feature-map.md"), expected)
        self.assertIn(Path("references/local-workflows.md"), expected)
        self.assertIn(Path("references/language-recovery.md"), expected)
        self.assertIn(Path("references/offline-web.md"), expected)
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
                    member = f"bin/{relative.as_posix()}"
                    if platform_id.startswith("windows-"):
                        with zipfile.ZipFile(archive) as zipped:
                            for path, data in content.items():
                                self.assertEqual(zipped.read(f"{member}/{path.as_posix()}"), data)
                    else:
                        member = f"{pack.payload_root_name('test', platform_id)}/{member}"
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
                'neverd_stage_cli_skill(neverd "$<TARGET_FILE_DIR:neverd>")\n'
                "add_custom_target(imported-engine)\n"
                'neverd_stage_cli_skill(imported-engine "${CMAKE_BINARY_DIR}/imported")\n'
                "install(TARGETS neverd RUNTIME DESTINATION bin)\n"
                "neverd_install_cli_skill()\n"
                "neverd_install_cli_skill(COMPONENT WebProduct)\n")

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
                    cmake("--build", build, "--config", "Release", "--target", "imported-engine")
                    self.assertEqual((build / "imported" / relative).read_bytes(), expected)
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
                    web = install / "web"
                    cmake("--install", build, "--config", "Release", "--prefix", web,
                          "--component", "WebProduct")
                    for item in skill.parent.rglob("*.md"):
                        self.assertEqual((web / "bin" / relative.parent /
                                          item.relative_to(skill.parent)).read_bytes(), item.read_bytes())

    @unittest.skipUnless(shutil.which("cmake"), "CMake is required")
    def test_desktop_archive_requires_all_cli_skill_documents(self):
        repo = Path(pack.__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory() as directory:
            product = Path(directory)
            for entry in ("bin/neverd", "bin/neverd-gui", "share/neverd/dependency-audit.txt"):
                write_exe(product / entry)
            for entry in ("features/rules", "pe", "elf", "macho", "linux-kernel/arm/64",
                          "linux-kernel/x86/64", "linux-kernel/x86/32"):
                (product / "bin/signature" / entry).mkdir(parents=True)
            bundle = product / "bin/skills/neverd-cli"
            shutil.copytree(repo / "resources/skills/neverd-cli", bundle)
            command = ["cmake", "-DCPACK_INSTALL_CMAKE_PROJECTS=fixture",
                       f"-DCPACK_TEMPORARY_DIRECTORY={product}",
                       f"-DCPACK_NEVERD_PYTHON={sys.executable}",
                       f"-DCPACK_NEVERD_SOURCE={repo}", f"-DCPACK_NEVERD_BUILD={repo / 'build'}",
                       "-P", str(repo / "cmake/NeverDCheckDesktopArchive.cmake")]
            subprocess.run(command, check=True)
            for document in bundle.rglob("*.md"):
                with self.subTest(document=document.name):
                    original = document.read_bytes()
                    document.unlink()
                    rejected = subprocess.run(command, text=True, capture_output=True)
                    self.assertNotEqual(rejected.returncode, 0)
                    self.assertIn(document.name, rejected.stderr)
                    document.write_bytes(original)
            (bundle / "SKILL.md").write_text("previous release", encoding="utf-8")
            stale = subprocess.run(command, text=True, capture_output=True)
            self.assertNotEqual(stale.returncode, 0)
            self.assertIn("SKILL.md", stale.stderr)
            shutil.copy2(repo / "resources/skills/neverd-cli/SKILL.md", bundle)
            # On Linux neverd becomes neverd-cli for most commands.
            command.insert(1, "-DCPACK_NEVERD_SYSTEM=Linux")
            alone = subprocess.run(command, text=True, capture_output=True)
            self.assertNotEqual(alone.returncode, 0)
            self.assertIn("missing bin/neverd-cli", alone.stderr)
            write_exe(product / "bin/neverd-cli")
            subprocess.run(command, check=True)

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("ninja")
                         and (shutil.which("c++") or shutil.which("cl")),
                         "CMake, Ninja and a C++ compiler are required")
    def test_only_qualification_tools_remain_outside_the_unified_cli(self):
        repo = Path(pack.__file__).resolve().parents[1]
        dev_tools = {"neverd-signature-bench", "neverd-signature-context-bench",
                     "neverd-med-bench", "neverd-fast-check", "neverd-sbf-corpus"}
        regular_tools = {"neverd-plugin-host", "neverd"}
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "tools").mkdir()
            shutil.copy2(repo / "tools/CMakeLists.txt", root / "tools/CMakeLists.txt")
            # Use the real developer target lists, substituting only the source
            # and link dependencies so the packaging test needs no LLVM build.
            (root / "main.cpp").write_text("int main() { return 0; }\n")
            (root / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.20)\n"
                "project(ToolScope CXX)\n"
                "add_library(test_mimalloc INTERFACE)\n"
                "function(neverd_link_mimalloc target)\n"
                "  target_link_libraries(${target} PRIVATE test_mimalloc)\n"
                "endfunction()\n"
                "function(add_neverd_tool name)\n"
                '  add_executable(${name} "${CMAKE_SOURCE_DIR}/main.cpp")\n'
                '  add_custom_command(TARGET ${name} POST_BUILD COMMAND "${CMAKE_COMMAND}" '
                '-E touch "${CMAKE_BINARY_DIR}/${name}.built")\n'
                "endfunction()\n"
                "add_subdirectory(tools)\n"
                # The excluded MIPS executable bypasses add_neverd_tool.
                "get_target_property(links neverd-mips-bench LINK_LIBRARIES)\n"
                "if(NOT test_mimalloc IN_LIST links)\n"
                '  message(FATAL_ERROR "neverd-mips-bench missed the process allocator")\n'
                "endif()\n")
            for tool in regular_tools:
                subdir = root / "tools" / tool
                subdir.mkdir()
                (subdir / "CMakeLists.txt").write_text(f"add_neverd_tool({tool})\n")
            for tool in ("neverd-bench", "neverd-sbf-corpus"):
                subdir = root / "tools" / tool
                subdir.mkdir()
                shutil.copy2(repo / "tools" / tool / "CMakeLists.txt", subdir)
            shutil.copy2(root / "main.cpp", root / "tools/neverd-bench/mips-bench.cpp")
            for relative in ("tools/common/transport", "tools/common/reading",
                             "lib/plugin", "lib/tools"):
                subdir = root / relative
                subdir.mkdir(parents=True)
                (subdir / "CMakeLists.txt").write_text("")

            def cmake(*args):
                result = subprocess.run(["cmake", *map(str, args)],
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

            for name, options, extra in (
                ("product", ["-DBUILD_TESTING=OFF", "-DNEVERD_BUILD_TESTS=OFF"], set()),
                ("solver", ["-DNEVERD_BUILD_SOLVER_BENCH=ON"], {"neverd-solver-bench"}),
                ("ctest", ["-DBUILD_TESTING=ON"], dev_tools),
                ("legacy-tests", ["-DNEVERD_BUILD_TESTS=ON"], dev_tools),
            ):
                with self.subTest(configuration=name):
                    build = root / name
                    cmake("-S", root, "-B", build, "-G", "Ninja", *options)
                    cmake("--build", build)
                    self.assertEqual({item.stem for item in build.glob("*.built")},
                                     regular_tools | extra)
                    if name == "product":
                        cmake("--build", build, "--target", *sorted(dev_tools))
                        self.assertEqual({item.stem for item in build.glob("*.built")},
                                         regular_tools | dev_tools)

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

    def test_macos_repair_preserves_existing_engine_host_entitlements_only(self):
        with mock.patch.object(pack, "is_macho", return_value=True), \
                mock.patch.object(pack.shutil, "which", return_value="/usr/bin/codesign"), \
                mock.patch.object(pack.subprocess, "run", return_value=subprocess.CompletedProcess([], 0)) as codesign:
            for name in ("neverd", "neverd-worker", "neverd-mcp", "neverd-web-mcp",
                         "neverd-plugin-host", "libneverd.dylib"):
                with self.subTest(name=name):
                    pack.sign_macos(Path(name))
                    command = codesign.call_args.args[0]
                    self.assertEqual("--preserve-metadata=entitlements" in command,
                                     name in {"neverd", "neverd-worker", "neverd-mcp"})
                    self.assertNotIn("--entitlements", command)
            codesign.return_value = subprocess.CompletedProcess([], 1, stderr="signing refused")
            with self.assertRaisesRegex(SystemExit, "signing refused"):
                pack.sign_macos(Path("neverd"))

    @unittest.skipIf(sys.platform == "win32", "requires ordinary POSIX symbolic links")
    def test_macos_keeps_dylib_names_used_by_the_web_archive_reader(self):
        # The loader asks for .77, even when the build machine's ICU symlinks
        # point to .77.1. An archive must work without that installation.
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            prefix = root / "build"
            libs = root / "icu" / "lib"
            libs.mkdir(parents=True)
            write_exe(prefix / "bin" / "neverd")
            write_exe(prefix / "bin" / "libneverd.dylib")
            for stem in ("libicuuc", "libicudata"):
                real = libs / f"{stem}.77.1.dylib"
                real.write_bytes(stem.encode())
                (libs / f"{stem}.77.dylib").symlink_to(real.name)
            uc = str(libs / "libicuuc.77.dylib")
            deps = {"neverd": ["@rpath/libneverd.dylib"],
                    "libneverd.dylib": [uc],
                    "libicuuc.77.1.dylib": ["@loader_path/libicudata.77.dylib"]}
            payload = root / "payload"
            with mock.patch.object(pack, "is_macho", return_value=True), \
                    mock.patch.object(pack, "macho_rpaths", return_value=[]), \
                    mock.patch.object(pack, "macho_dependencies", side_effect=lambda p: deps.get(p.name, [])), \
                    mock.patch.object(pack, "rewrite_macos"), mock.patch.object(pack, "sign_macos"):
                pack.stage_payload(prefix, payload, "macos-arm64")
            output = payload / "bin"
            for stem in ("libicuuc", "libicudata"):
                library = output / f"{stem}.77.dylib"
                self.assertTrue(library.is_file(), library)
                self.assertFalse(library.is_symlink())
                self.assertEqual(library.read_bytes(), stem.encode())
            self.assertEqual(pack.bundled_loader_path(output / "libneverd.dylib", uc, output),
                             "@loader_path/libicuuc.77.dylib")

    def test_macos_desktop_engine_is_rebased_for_cli_and_services(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            desktop = root / "installed desktop"
            frameworks = desktop / "NeverD.app/Contents/Frameworks"
            engine = "libneverd.dylib"
            relative = "@loader_path/../NeverD.app/Contents/Frameworks/" + engine
            hosts = ("neverd", "neverd-worker", "neverd-mcp")
            for host in hosts:
                write_exe(desktop / "bin" / host)
            write_exe(frameworks / engine, b"engine")
            write_exe(frameworks / "libicuuc.77.dylib", b"icu")
            write_exe(frameworks / "unrelated.dylib")
            deps = {name: [relative] for name in hosts}
            deps[engine] = ["@rpath/libicuuc.77.dylib"]
            payload = root / "payload"
            with mock.patch.object(pack, "is_macho", return_value=True), \
                    mock.patch.object(pack, "macho_rpaths", return_value=[]), \
                    mock.patch.object(pack, "macho_dependencies", side_effect=lambda p: deps.get(p.name, [])), \
                    mock.patch.object(pack, "rewrite_macos"), mock.patch.object(pack, "sign_macos"):
                pack.stage_payload(desktop, payload, "macos-arm64")
            output = payload / "bin"
            self.assertEqual({p.name for p in output.iterdir()},
                             {*hosts, engine, "libicuuc.77.dylib", "skills"})
            for host in hosts:
                self.assertEqual(pack.bundled_loader_path(output / host, relative, output),
                                 "@loader_path/" + engine)

    def test_macos_standalone_drops_build_and_desktop_search_paths(self):
        binary = Path("bin/neverd-mcp")
        stale = ["/fixture-build/project/bin",
                 "@loader_path/../NeverD.app/Contents/Frameworks"]
        with mock.patch.object(pack, "is_macho", return_value=True), \
                mock.patch.object(pack, "macho_dependencies", return_value=[]), \
                mock.patch.object(pack, "macho_rpaths", return_value=[*stale, "@loader_path"]), \
                mock.patch.object(pack.subprocess, "run") as run:
            pack.rewrite_macos(binary, binary.parent)
        self.assertCountEqual([call.args[0] for call in run.call_args_list],
                              [["install_name_tool", "-delete_rpath", item, str(binary)] for item in stale])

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
            # On Linux neverd becomes neverd-cli for most commands.
            with self.assertRaisesRegex(SystemExit, "missing .*neverd-cli"):
                pack.verify_standalone(payload, "linux-x86_64")
            write_exe(payload / "bin" / "neverd-cli")
            pack.verify_standalone(payload, "linux-x86_64")
            (payload / "signature").mkdir()
            with self.assertRaisesRegex(SystemExit, "signature"):
                pack.verify_standalone(payload, "linux-x86_64")


    def test_verify_skips_running_cross_built_linux_binaries(self):
        with tempfile.TemporaryDirectory() as directory:
            payload = Path(directory) / "payload"
            (payload / "bin").mkdir(parents=True)
            for name in ("neverd", "neverd-cli"):
                write_elf(payload / "bin" / name, machine=183)
                (payload / "bin" / name).chmod(0o755)
            with mock.patch.object(pack, "elf_host_machine", return_value=62), \
                    mock.patch.object(pack.subprocess, "run") as run:
                pack.verify_standalone(payload, "linux-arm64")
            run.assert_not_called()
            with mock.patch.object(pack, "elf_host_machine", return_value=183), \
                    mock.patch.object(pack.subprocess, "run",
                                      return_value=subprocess.CompletedProcess([], 0, "", "")) as run:
                pack.verify_standalone(payload, "linux-arm64")
            run.assert_called_once()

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
    def test_search_path_is_added_only_where_a_library_is_searched(self):
        for needed, searched in (("", False), ("libm.so.6\nlibc.so.6\n", False),
                                 ("libneverd.so\nlibc.so.6\n", True)):
            with self.subTest(needed=needed), \
                    mock.patch.object(pack, "is_elf", return_value=True), \
                    mock.patch.object(pack.shutil, "which", return_value="/usr/bin/patchelf"), \
                    mock.patch.object(pack, "run_text", return_value=needed), \
                    mock.patch.object(pack.subprocess, "run") as run:
                pack.rewrite_linux(Path("bin/neverd"))
                self.assertEqual(run.called, searched)

    def test_only_engine_with_private_python_prioritizes_packaged_libraries(self):
        with tempfile.TemporaryDirectory() as folder, \
                mock.patch.object(pack, "is_elf", return_value=True), \
                mock.patch.object(pack.shutil, "which", return_value="/usr/bin/patchelf"), \
                mock.patch.object(pack, "run_text", return_value="libpython3.12.so.1.0"), \
                mock.patch.object(pack.subprocess, "run") as run:
            root = Path(folder)
            engine = root / "libneverd.so"
            pack.rewrite_linux(engine)
            self.assertNotIn("--force-rpath", run.call_args.args[0])
            (root / "python/lib").mkdir(parents=True)
            pack.rewrite_linux(engine)
            self.assertIn("--force-rpath", run.call_args.args[0])
            pack.rewrite_linux(root / "neverd-worker")
            self.assertNotIn("--force-rpath", run.call_args.args[0])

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

            # Force the ldd fallback even if the host has a matching libpython
            # in a directory normally searched before the ldd result.
            with mock.patch.object(pack, "run_text", side_effect=fake_run), \
                    mock.patch.object(pack.shutil, "which", return_value=None), \
                    mock.patch.object(pack, "elf_search_dirs", return_value=[root / "bin"]):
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
            for name in ("libneverd.so", "libservice.so", "libicudata.so.73.2", "libicuuc.so.73.2",
                         "libicui18n.so.73.2"):
                write_elf(build_bin / name, machine=62)
            needed = {
                "neverd": ["libneverd.so", "libc.so.6"],
                "neverd-mcp": ["libneverd.so", "libservice.so", "libc.so.6"],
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
            self.assertIn("neverd-mcp", names)
            self.assertIn("libservice.so", names)
            self.assertIn("libneverd.so", names)
            self.assertIn("libpython3.12.so.1.0", names)
            self.assertFalse({n for n in names if "icu" in n}, names)
            self.assertFalse(names & {"neverd-harness", "ndh"}, names)

    def test_windows_cli_rejects_python_runtime_for_another_architecture(self):
        def pe(machine):
            dos = bytearray(b"MZ" + b"\0" * 62)
            struct.pack_into("<I", dos, 0x3C, 64)
            coff = b"PE\0\0" + struct.pack("<HHIIIHH", machine, 0, 0, 0, 0, 240, 0x2022)
            optional = bytearray(240)
            struct.pack_into("<H", optional, 0, 0x20B)
            return bytes(dos) + coff + bytes(optional)

        for platform, target, other in (("windows-arm64", 0xAA64, 0x8664),
                                        ("windows-x64", 0x8664, 0xAA64)):
            for name in ("python312.dll", "_ctypes.pyd"):
                with self.subTest(platform=platform, file=name), \
                        tempfile.TemporaryDirectory() as directory:
                    root = Path(directory)
                    prefix = root / "stage"
                    write_exe(prefix / "bin" / "neverd.exe", pe(target))
                    write_exe(prefix / "bin" / "python312.dll", pe(target))
                    write_exe(prefix / "bin" / "python312._pth", b"python312.zip\n.\n")
                    write_exe(prefix / "bin" / "python312.zip", b"PK")
                    write_exe(prefix / "bin" / "_ctypes.pyd", pe(target))
                    write_exe(prefix / "share/neverd/licenses/CPython/LICENSE.txt", b"PSF")
                    pack.stage_payload(prefix, root / "ok", platform)
                    write_exe(prefix / "bin" / name, pe(other))
                    with self.assertRaisesRegex(SystemExit, name.replace(".", "\\.") + " has PE machine"):
                        pack.stage_payload(prefix, root / "bad", platform)

if __name__ == "__main__":
    unittest.main()
