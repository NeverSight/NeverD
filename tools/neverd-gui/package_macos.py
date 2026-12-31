#!/usr/bin/env python3
"""Assemble and audit an ad-hoc-signed, relocatable NeverD macOS application."""
from __future__ import annotations

import argparse
import hashlib
import itertools
import json
import os
import pathlib
import plistlib
import re
import shutil
import subprocess
import sys

Path = pathlib.Path
SYSTEM_PREFIXES = ("/usr/lib/", "/System/")
LICENSE_PATTERN = re.compile(r"license|licence|copying|copyright|notice|authors|^(?:l?gpl|agpl|bsd|mit)[-.]", re.I)


def run(*args: str | Path) -> None:
    result = subprocess.run([str(arg) for arg in args], capture_output=True, text=True)
    if result.returncode:
        raise RuntimeError(f"Command failed: {args[0]}\n{result.stderr}\n{result.stdout}")


def output(*args: str | Path) -> str:
    return subprocess.check_output([str(arg) for arg in args], text=True)


def macho(path: Path) -> bool:
    if path.is_symlink() or not path.is_file():
        return False
    with path.open("rb") as stream:
        return stream.read(4) in {bytes.fromhex(value) for value in
                                 ("cffaedfe", "cefaedfe", "feedfacf", "feedface", "cafebabe", "bebafeca", "cafebabf", "bfbafeca")}


def dependencies(path: Path) -> list[str]:
    return [line.strip().split(" (", 1)[0] for line in output("otool", "-L", path).splitlines()[1:]
            if line.startswith("\t")]


def install_id(path: Path) -> str | None:
    lines = [line for line in output("otool", "-D", path).splitlines()
             if line and not line.endswith(":") and not line.startswith("Archive :")]
    return lines[0] if lines else None


def rpaths(path: Path) -> list[str]:
    return re.findall(r"cmd LC_RPATH\s+cmdsize \d+\s+path (.+?) \(offset", output("otool", "-l", path))


def framework_relative(path: str) -> Path:
    if ".framework/" in path:
        prefix, suffix = path.split(".framework/", 1)
        return Path(Path(prefix).name + ".framework") / suffix
    return Path(Path(path).name)


def homebrew_prefix(origin: Path) -> Path | None:
    parts = origin.resolve().parts
    if "Cellar" not in parts:
        return None
    cellar = parts.index("Cellar")
    return Path(*parts[:cellar + 3]) if len(parts) >= cellar + 3 else None


def copy_dependency(origin: Path, relative: Path, frameworks: Path, origins: set[Path]) -> None:
    origin = origin.resolve()
    origins.add(origin)
    destination = frameworks / relative
    if destination.exists():
        return
    if ".framework" in str(relative):
        framework_name = relative.parts[0]
        origin_framework = Path(origin.as_posix().split(".framework/", 1)[0] + ".framework")
        shutil.copytree(origin_framework, frameworks / framework_name, symlinks=True, dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns("Headers", "*.prl", "_CodeSignature", "__pycache__",
                                                      "site-packages", "test", "tests"))
        # Homebrew Python can ship only Versions/<version>, without the links
        # codesign requires to recognize the enclosing framework bundle.
        parts = origin.relative_to(origin_framework).parts
        if len(parts) == 3 and parts[0] == "Versions":
            copied_framework = frameworks / framework_name
            for name, target in (("Versions/Current", parts[1]),
                                 (parts[2], "Versions/Current/" + parts[2]),
                                 ("Resources", "Versions/Current/Resources")):
                link = copied_framework / name
                if not os.path.lexists(link):
                    link.symlink_to(Path(target), target_is_directory=(link.parent / target).is_dir())
    else:
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(origin, destination)


def resolve_embedded(dependency: str, image: Path, bundle: Path) -> Path | None:
    frameworks = bundle / "Contents/Frameworks"
    if dependency.startswith("@loader_path/"):
        candidate = image.parent / dependency.removeprefix("@loader_path/")
    elif dependency.startswith("@executable_path/"):
        executable_dir = bundle / "Contents/MacOS" if image.is_relative_to(bundle) else image.parent
        candidate = executable_dir / dependency.removeprefix("@executable_path/")
    elif dependency.startswith("@rpath/"):
        candidate = frameworks / dependency.removeprefix("@rpath/")
    else:
        return None
    candidate = candidate.resolve()
    if candidate.is_relative_to(bundle) and candidate.exists():
        return candidate
    return None


def validate_and_prune_sql_drivers(bundle: Path) -> None:
    """Keep SQLite for project databases; validate every entry before pruning."""
    bundle = bundle.absolute()
    if ".." in bundle.parts:
        raise RuntimeError(f"Invalid bundle path for SQL deployment: {bundle}")
    for ancestor in reversed((bundle, *bundle.parents)):
        if ancestor.is_symlink() or not ancestor.is_dir():
            raise RuntimeError(f"SQL deployment requires a real directory: {ancestor}")
    root = bundle.resolve(strict=True)
    drivers = bundle / "Contents/PlugIns/sqldrivers"
    for directory in (bundle / "Contents", bundle / "Contents/PlugIns", drivers):
        if directory.is_symlink():
            raise RuntimeError(f"SQL deployment rejects a symlink directory: {directory}")
        if not directory.exists():
            consumers = (bundle / "Contents/Frameworks/QtSql.framework",
                         bundle / "Contents/Frameworks/QtQmlLocalStorage.framework",
                         bundle / "Contents/Resources/qml/QtQuick/LocalStorage")
            if any(os.path.lexists(path) for path in consumers):
                raise RuntimeError("Deployed SQL/LocalStorage requires the SQLite driver directory")
            return
        if not directory.is_dir() or not directory.resolve(strict=True).is_relative_to(root):
            raise RuntimeError(f"Invalid SQL deployment directory: {directory}")
    sqlite = "libqsqlite.dylib"
    optional = {"libqsqlmimer.dylib", "libqsqlodbc.dylib", "libqsqlpsql.dylib"}
    entries = list(drivers.iterdir())
    for entry in entries:
        if entry.name not in optional | {sqlite} or entry.is_symlink() or not entry.is_file():
            raise RuntimeError(f"Unexpected SQL driver entry: {entry}")
    if not any(entry.name == sqlite for entry in entries):
        raise RuntimeError("SQL driver directory must contain libqsqlite.dylib")
    for entry in entries:
        if entry.name in optional:
            entry.unlink()


def repair_dependencies(bundle: Path, qt: Path, origins: set[Path], executables=()) -> None:
    frameworks = bundle / "Contents/Frameworks"
    qt_libs = Path(output(qt / "bin/qmake", "-query", "QT_INSTALL_LIBS").strip())
    qt_qml = Path(output(qt / "bin/qmake", "-query", "QT_INSTALL_QML").strip())
    qt_plugins = Path(output(qt / "bin/qmake", "-query", "QT_INSTALL_PLUGINS").strip())
    brew_formula = homebrew_prefix(qt)
    brew_lib = brew_formula.parents[2] / "lib" if brew_formula else qt_libs
    inspected: set[Path] = set()
    copied_libraries: dict[Path, Path] = {}
    while True:
        candidates = [path for path in itertools.chain(executables, bundle.rglob("*"))
                      if path not in inspected and macho(path)]
        if not candidates:
            break
        for image in candidates:
            inspected.add(image)
            # Track sources even for libraries already copied by macdeployqt.
            source_candidates = [brew_lib / image.name]
            if image.is_relative_to(frameworks):
                source_candidates.insert(0, qt_libs / image.relative_to(frameworks))
            for directory, origin_directory in ((bundle / "Contents/PlugIns", qt_plugins),
                                                 (bundle / "Contents/Resources/qml", qt_qml)):
                if image.is_relative_to(directory):
                    source_candidates.insert(0, origin_directory / image.relative_to(directory))
            if image in copied_libraries:
                source_candidates.insert(0, copied_libraries[image])
            for candidate in source_candidates:
                if candidate.is_file():
                    origins.add(candidate.resolve()); break
            identity = install_id(image)
            if identity:
                new_id = ("@rpath/" + str(image.relative_to(frameworks))) if image.is_relative_to(frameworks) else "@loader_path/" + image.name
                if identity != new_id:
                    run("install_name_tool", "-id", new_id, image)
                identity = new_id
            for dependency in dependencies(image):
                if dependency == identity or dependency.startswith(SYSTEM_PREFIXES):
                    continue
                embedded = resolve_embedded(dependency, image, bundle)
                if embedded:
                    if image in executables and dependency.startswith("@rpath/"):
                        loader_path = "@loader_path/" + os.path.relpath(embedded, image.parent)
                        run("install_name_tool", "-change", dependency, loader_path, image)
                    continue
                if dependency.startswith("/"):
                    origin = Path(dependency)
                    relative = Path(framework_relative(dependency))
                elif dependency.startswith("@rpath/"):
                    relative = Path(dependency.removeprefix("@rpath/"))
                    origin = qt_libs / relative
                    if not origin.exists():
                        origin = qt / "lib" / relative
                elif dependency.startswith("@loader_path/") and image in copied_libraries:
                    # A copied dylib can import a sibling from its own provider
                    # (e.g. ICU data). Never guess it from the Qt installation.
                    name = dependency.removeprefix("@loader_path/")
                    relative = Path(name)
                    directory = copied_libraries[image].parent
                    origin = directory / relative
                    if relative.name != name or origin.resolve().parent != directory:
                        raise RuntimeError(f"Escaping loader dependency {dependency} in {image}")
                else:
                    raise RuntimeError(f"Unresolved or escaping relative dependency {dependency} in {image}")
                if not origin.is_file():
                    raise RuntimeError(f"Unresolved dependency {dependency} in {image}")
                copy_dependency(origin, relative, frameworks, origins)
                if relative.parent == Path(".") and relative.suffix == ".dylib":
                    copied_libraries[frameworks / relative] = origin.resolve()
                if dependency.startswith("@loader_path/"):
                    continue
                replacement = "@rpath/" + str(relative)
                if replacement != dependency:
                    run("install_name_tool", "-change", dependency, replacement, image)
            # Every remaining search path must be relative to the bundle/system.
            for search in rpaths(image):
                if search.startswith("/") and not search.startswith(SYSTEM_PREFIXES):
                    run("install_name_tool", "-delete_rpath", search, image)
            local_frameworks = "@loader_path/" + os.path.relpath(frameworks, image.parent)
            if any(dependency.startswith("@rpath/") and dependency != identity for dependency in dependencies(image)) and local_frameworks not in rpaths(image):
                run("install_name_tool", "-add_rpath", local_frameworks, image)


def audit_bundle(bundle: Path) -> dict:
    problems = []
    minimum = (0, 0)
    images = []
    for path in bundle.rglob("*"):
        if path.is_symlink():
            target = path.resolve()
            if not target.is_relative_to(bundle) or not target.exists():
                problems.append(f"Escaping or dangling symlink: {path.relative_to(bundle)} -> {os.readlink(path)}")
        if not macho(path):
            continue
        image_dependencies = dependencies(path)
        identity = install_id(path)
        for dependency in image_dependencies:
            if dependency == identity or dependency.startswith(SYSTEM_PREFIXES):
                continue
            if not resolve_embedded(dependency, path, bundle):
                problems.append(f"Unresolved dependency in {path.relative_to(bundle)}: {dependency}")
        commands = output("otool", "-l", path)
        versions = re.findall(r"cmd LC_BUILD_VERSION\s+cmdsize \d+\s+platform 1\s+minos ([0-9.]+)", commands)
        versions += re.findall(r"cmd LC_VERSION_MIN_MACOSX\s+cmdsize \d+\s+version ([0-9.]+)", commands)
        for version in versions:
            minimum = max(minimum, tuple(int(part) for part in version.split(".")))
        images.append({"path": str(path.relative_to(bundle)), "dependencies": image_dependencies,
                       "minimum_macos": versions, "sha256_before_signing": hashlib.sha256(path.read_bytes()).hexdigest()})
    if problems:
        raise RuntimeError("Bundle audit failed:\n" + "\n".join(problems))
    return {"minimum_macos": ".".join(map(str, minimum)), "images": images}


def copy_runtime_notices(licenses: Path, origins: set[Path], root: Path) -> None:
    components = []
    for prefix in sorted({prefix for origin in origins if (prefix := homebrew_prefix(origin))}):
        destination = licenses / (prefix.parent.name + "-" + prefix.name)
        destination.mkdir(exist_ok=True)
        files = [path for path in prefix.iterdir() if path.is_file() and LICENSE_PATTERN.search(path.name)]
        sbom = prefix / "sbom.spdx.json"
        if sbom.is_file():
            files.append(sbom)
        for path in files:
            shutil.copy2(path, destination / path.name)
        for path in (prefix / "share/qt/sbom").glob("*.spdx"):
            shutil.copy2(path, destination / path.name)
        components.append({"component": prefix.parent.name, "version": prefix.name,
                           "notices": str(destination.relative_to(root))})
    (licenses / "COMPONENTS.json").write_text(json.dumps(components, indent=2) + "\n")


def copy_notices(bundle: Path, source: Path, origins: set[Path], qt_version: str,
                 qt_licenses: Path, kddw_source: Path, json_license: Path,
                 engine_notices: Path) -> None:
    licenses = bundle / "Contents/Resources/Licenses"
    licenses.mkdir()
    for name in ("LICENSE", "NOTICE", "ATTRIBUTION.md", "THIRD_PARTY_NOTICES.md"):
        shutil.copy2(source.parents[1] / name, licenses / ("NeverD-" + name))
    shutil.copytree(source.parents[1] / "LICENSES/zlib", licenses / "zlib")
    if engine_notices.is_dir():
        shutil.copytree(engine_notices, licenses / "Engine")
    if not qt_licenses.is_dir():
        raise RuntimeError(f"Qt {qt_version} license directory required: {qt_licenses}")
    shutil.copytree(qt_licenses, licenses / ("Qt-" + qt_version))
    if not kddw_source.is_dir() or not json_license.is_file():
        raise RuntimeError("Supply KDDockWidgets source and nlohmann/json license from the matching build")
    shutil.copytree(kddw_source / "LICENSES", licenses / "KDDockWidgets-2.4.1")
    for name in ("LICENSE.txt", "3RDPARTY.md"):
        shutil.copy2(kddw_source / name, licenses / "KDDockWidgets-2.4.1" / name)
    shutil.copy2(json_license, licenses / "nlohmann-json-LICENSE.MIT")
    copy_runtime_notices(licenses, origins, bundle)
    (licenses / "README.txt").write_text(
        "NeverD is AGPL-3.0-only; see its complete license and notices here.\n"
        "KDDockWidgets 2.4.1 is included under GPL-3.0-only; upstream alternative notices are preserved.\n"
        "Qt library/module licenses and their third-party notices are recorded in the bundled SPDX catalogs.\n"
        "Python and additional Homebrew runtime component notices are in versioned component folders.\n"
        "Source: https://github.com/NeverSight/NeverD (including the GUI changes used for this build).\n"
        "This local development bundle is ad-hoc signed, not notarized or a public release.\n"
        "Before distribution, provide matching complete corresponding source and dependency source as required.\n")


# The executables that run the engine, which may emulate code with HVF.
ENGINE_HOSTS = ("neverd-worker", "neverd-mcp")


def workbench_input(build: Path) -> Path:
    """Find the GUI in current and earlier desktop builds."""
    for relative in ("bin/neverd-gui.app/Contents/MacOS/neverd-gui", "bin/neverd-gui",
                     "Applications/NeverD.app/Contents/MacOS/NeverD"):
        program = build / relative
        if program.is_file():
            return program
    raise FileNotFoundError(f"No Qt workbench executable in {build}")


def harness_inputs(build: Path, bundle: Path) -> list[tuple[str, Path, Path]]:
    """Resolve the Harness artifacts from an enabled desktop build."""
    cache = build / "CMakeCache.txt"
    # NEVERD_HARNESS_ENABLED records the build's decision; caches written before
    # NEVERD_BUILD_HARNESS took AUTO kept it as a boolean option.
    if not cache.is_file():
        return []
    options = cache.read_text(encoding="utf-8")
    if not re.search(
            r"^(?:NEVERD_HARNESS_ENABLED:INTERNAL|NEVERD_BUILD_HARNESS:BOOL)=(?:ON|TRUE|1)$",
            options, flags=re.MULTILINE | re.IGNORECASE):
        return []
    joint = "CMAKE_PROJECT_NAME:STATIC=NeverD" in options.splitlines()
    desktop = build / "tools/neverd-gui" if joint else build
    core = build / "tools/neverd-harness" if joint else build / "harness-gui/harness"
    notices = bundle / "Contents/Resources/licenses/monty"
    package = build / "bin/neverd-gui.app/Contents/PlugIns/neverd-harness-ui"
    if not package.is_dir():
        package = desktop / "harness-ui"
    manifest = package / "plugin.json"
    declaration = json.loads(manifest.read_text(encoding="utf-8"))
    library = declaration["components"][0]["entry"]["library"]
    if not library or Path(library).name != library or library in (".", ".."):
        raise RuntimeError("Invalid bundled Harness module filename")
    directory = bundle / "Contents/PlugIns/neverd-harness-ui"
    return [
        ("neverd-harness", build / "bin/neverd-harness",
         bundle / "Contents/MacOS/neverd-harness"),
        ("Harness plugin manifest", manifest, directory / manifest.name),
        ("Harness GUI module", package / library, directory / library),
        ("neverd-harness-python", build / "bin/neverd-harness-python",
         bundle / "Contents/MacOS/neverd-harness-python"),
        ("Monty dependency manifest", core / "harness-python/monty.cdx.json", notices / "monty.cdx.json"),
        ("Monty license", Path(__file__).resolve().parents[1] / "neverd-harness/runtime/Monty-LICENSE.txt",
         notices / "Monty-LICENSE.txt"),
    ]


def sign_bundle(bundle: Path, entitlements: Path | None) -> None:
    """Sign leaves, retain the engine hosts' HVF entitlement, then audit it."""
    hosts = [bundle / "Contents/MacOS" / name for name in ENGINE_HOSTS] if entitlements else []
    for image in sorted((path for path in bundle.rglob("*") if macho(path)),
                        key=lambda path: len(path.parts), reverse=True):
        flags = ["--entitlements", entitlements] if image in hosts else []
        run("codesign", "--force", "--sign", "-", *flags, image)
    run("codesign", "--force", "--deep", "--sign", "-",
        "--preserve-metadata=entitlements", bundle)
    run("codesign", "--verify", "--deep", "--strict", bundle)
    for host in hosts:
        actual = plistlib.loads(output("codesign", "--display", "--entitlements", ":-", host).encode())
        if actual.get("com.apple.security.hypervisor") is not True:
            raise RuntimeError(f"Packaged {host.name} lost its Hypervisor entitlement")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--engine", type=Path, required=True)
    parser.add_argument("--qt-dir", type=Path, required=True)
    parser.add_argument("--qt-platform-plugin", type=Path,
                        help="Cocoa plugin built for this exact Qt kit, replacing its deployed plugin")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--qt-licenses", type=Path)
    parser.add_argument("--kddw-source", type=Path)
    parser.add_argument("--json-license", type=Path)
    parser.add_argument("--release-id", default=os.environ.get("NEVERD_RELEASE_ID", ""))
    parser.add_argument("--bundle-signatures", action="store_true",
                        help="Copy the signature tree into the signed bundle")
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("This packaging script requires macOS")
    bundle = args.output.resolve()
    if bundle.suffix != ".app" or bundle.exists():
        parser.error("--output must be a new .app path")
    if args.qt_platform_plugin and not macho(args.qt_platform_plugin):
        parser.error("--qt-platform-plugin must be a regular Mach-O plugin")
    source = Path(__file__).resolve().parent
    macos, frameworks, resources = (bundle / "Contents" / name for name in ("MacOS", "Frameworks", "Resources"))
    harness = harness_inputs(args.build_dir, bundle)
    for directory in (macos, frameworks, resources):
        directory.mkdir(parents=True)
    inputs = [("neverd-gui", workbench_input(args.build_dir), macos / "NeverD")]
    inputs.extend((name, args.build_dir / "bin" / name, macos / name)
                  for name in ENGINE_HOSTS)
    inputs.append(("libneverd.dylib", args.engine, frameworks / "libneverd.dylib"))
    inputs.extend(harness)
    for name, origin, copied in inputs:
        copied.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(origin, copied)
    build_inputs = [{"name": name, "path": str(copied.relative_to(bundle)),
                     "sha256": hashlib.sha256(copied.read_bytes()).hexdigest()}
                    for name, origin, copied in inputs]
    origins = {args.engine.resolve()}
    python_sdk = args.engine.parent / "sdk/python"
    if python_sdk.is_dir():
        shutil.copytree(python_sdk, resources / "sdk/python",
                        ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
    zenella = Path("plugins/architectures/zenella")
    if (args.engine.parent / zenella).is_dir():
        shutil.copytree(args.engine.parent / zenella, resources / zenella,
                        ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
    for dependency in dependencies(args.engine):
        if dependency.startswith("/") and "/Python.framework/" in dependency:
            relative = Path(framework_relative(dependency))
            copy_dependency(Path(dependency), relative, frameworks, origins)
            run("install_name_tool", "-change", dependency, "@rpath/" + str(relative), frameworks / "libneverd.dylib")
    release_id = args.release_id
    if not release_id:
        cache = args.build_dir / "CMakeCache.txt"
        if cache.is_file():
            for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
                if line.startswith("NEVERD_RELEASE_ID:"):
                    release_id = line.split("=", 1)[-1]
                    break
    if not release_id:
        release_id = "3389.0.1"
    plist = {"CFBundleName": "NeverD", "CFBundleDisplayName": "NeverD", "CFBundleExecutable": "NeverD",
             "CFBundleIdentifier": "dev.neversight.neverd", "CFBundlePackageType": "APPL",
             "CFBundleShortVersionString": release_id, "CFBundleVersion": release_id, "NSHighResolutionCapable": True,
             # neverd:// links clicked anywhere open in the workbench, which LaunchServices hands them.
             "CFBundleURLTypes": [{"CFBundleURLName": "dev.neversight.neverd.link",
                                   "CFBundleURLSchemes": ["neverd"]}]}
    icon = source / "resources/NeverD.icns"
    if icon.is_file():
        shutil.copy2(icon, resources / icon.name)
        plist["CFBundleIconFile"] = icon.name
    with (bundle / "Contents/Info.plist").open("wb") as stream:
        plistlib.dump(plist, stream)
    for host in ENGINE_HOSTS:
        run("install_name_tool", "-add_rpath", "@executable_path/../Frameworks", macos / host)
    # Preserve dependency discovery before macdeployqt rewrites framework
    # extensions' absolute library paths. It can rewrite Python's _sqlite3
    # reference without copying the keg-only SQLite library it names.
    repair_dependencies(bundle, args.qt_dir, origins)
    # Qt 6.8 does not support -no-codesign. Any deployment-time signatures
    # are regenerated after dependency repairs by the signing steps below.
    executables = [macos / host for host in ENGINE_HOSTS]
    if harness:
        executables.append(macos / "neverd-harness")
    run(args.qt_dir / "bin/macdeployqt", bundle,
        *("-executable=" + str(executable) for executable in executables), "-libpath=" + str(args.qt_dir / "lib"),
        "-libpath=" + str(frameworks))
    # The workbench embeds its own catalogs. Standard Qt controls load their
    # translations from QLibraryInfo, which must also resolve inside this app.
    qt_translations = Path(output(args.qt_dir / "bin/qmake", "-query", "QT_INSTALL_TRANSLATIONS").strip())
    translations = resources / "translations"
    translations.mkdir(exist_ok=True)
    for catalog in sorted((source / "i18n").glob("neverd_*.ts")):
        qt_catalog = qt_translations / ("qtbase_" + catalog.stem.removeprefix("neverd_") + ".qm")
        if qt_catalog.is_file():
            shutil.copy2(qt_catalog, translations / qt_catalog.name)
    shutil.copy2(source / "resources/macos-qt.conf", resources / "qt.conf")
    if args.qt_platform_plugin:
        destination = bundle / "Contents/PlugIns/platforms/libqcocoa.dylib"
        if not destination.is_file() or destination.is_symlink():
            raise RuntimeError("macdeployqt did not deploy a regular Cocoa plugin")
        shutil.copy2(args.qt_platform_plugin, destination)
        origins.add(args.qt_platform_plugin.resolve())
        build_inputs.append({"name": "libqcocoa.dylib",
                             "path": str(destination.relative_to(bundle)),
                             "sha256": hashlib.sha256(destination.read_bytes()).hexdigest()})
    validate_and_prune_sql_drivers(bundle)
    repair_dependencies(bundle, args.qt_dir, origins)
    report = audit_bundle(bundle)
    report["build_inputs"] = build_inputs
    plist["LSMinimumSystemVersion"] = report["minimum_macos"]
    with (bundle / "Contents/Info.plist").open("wb") as stream:
        plistlib.dump(plist, stream)
    version = output(args.qt_dir / "bin/qmake", "-query", "QT_VERSION").strip()
    kddw_source = args.kddw_source or args.build_dir / "_deps/neverd_docking-src"
    json_license = args.json_license or args.build_dir / "_deps/neverd_worker_json-src/LICENSE.MIT"
    copy_notices(bundle, source, origins, version, args.qt_licenses or source / "licenses" / ("Qt-" + version),
                 kddw_source, json_license, args.engine.parent / "licenses")
    (resources / "dependency-audit.json").write_text(json.dumps(report, indent=2) + "\n")
    if args.bundle_signatures:
        run("cmake", f"-Dsignature_bundle={bundle}", "-Dsignature_bundle_macos=ON", "-P",
            source.parents[1] / "cmake/NeverDStageSignatures.cmake")
    # Dependency repair invalidates Mach-O signatures. Preserve entitlements
    # when the final recursive bundle signing revisits the engine hosts.
    sign_bundle(bundle, source.parents[1] / "resources/macos/neverd-hypervisor.entitlements")
    run(sys.executable, source / "check_release_paths.py", bundle, source.parents[1], args.build_dir, args.engine.parent)
    print(json.dumps({"bundle": str(bundle), "minimum_macos": report["minimum_macos"], "macho_images": len(report["images"])}))


if __name__ == "__main__":
    main()
