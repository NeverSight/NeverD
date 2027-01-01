#!/usr/bin/env python3
"""Build an unsigned macOS installer package that installs bundles at fixed paths."""
from __future__ import annotations

import argparse
import os
from pathlib import Path, PurePosixPath
import plistlib
import posixpath
import shutil
import tempfile

from package_macos import dependencies, macho, rpaths, run, sign_bundle


ENTITLEMENTS = Path(__file__).resolve().parents[2] / "resources/macos/neverd-hypervisor.entitlements"
LAUNCHERS = {"nd-gui": "NeverD", "ndh-gui": "NeverD Harness"}


def disable_relocation(bundles: list[dict]) -> None:
    for bundle in bundles:
        bundle["BundleIsRelocatable"] = False
        disable_relocation(bundle.get("ChildBundles", []))


def build(root: Path, version: str, package: Path, identifier: str = "dev.neversight.neverd") -> None:
    for relative in ("usr/local/bin/signature", "usr/local/signature"):
        if os.path.lexists(root / relative):
            raise ValueError(f"The signed installer must not contain the signature database: {root / relative}")
    applications = root / "Applications"
    if applications.is_dir():
        for app in applications.glob("*.app"):
            for subdir in ("Resources", "MacOS"):
                signature = app / "Contents" / subdir / "signature"
                if os.path.lexists(signature):
                    raise ValueError(f"The signed installer must not contain the signature database: {signature}")
    with tempfile.TemporaryDirectory(prefix="neverd-pkg-") as temporary:
        component = Path(temporary) / "components.plist"
        run("pkgbuild", "--analyze", "--root", root, component)
        with component.open("rb") as stream:
            bundles = plistlib.load(stream)
        disable_relocation(bundles)
        with component.open("wb") as stream:
            plistlib.dump(bundles, stream)
        run("pkgbuild", "--root", root, "--component-plist", component,
            "--identifier", identifier, "--version", version, "--install-location", "/", package)


def installed_path(relative: str) -> str:
    """Map a path in the unsigned desktop distribution to its installer location."""
    path = PurePosixPath(relative)
    top = path.parts[0]
    if top.endswith(".app"):
        return str(PurePosixPath("Applications") / path)
    if top in ("bin", "include", "share"):
        return str(PurePosixPath("usr/local") / path)
    raise ValueError(f"Unexpected desktop distribution entry: {relative}")


def contained(relative: str) -> bool:
    return relative not in ("", ".", "..") and not relative.startswith(("../", "/"))


def stage_desktop(desktop: Path, root: Path) -> None:
    """Create a slim installer root from the unsigned desktop distribution layout."""
    desktop = desktop.resolve(strict=True)
    if root.resolve().is_relative_to(desktop):
        raise ValueError(f"Installer root {root} must be outside the desktop distribution")
    required = [desktop / "NeverD.app", desktop / "bin", desktop / "include", desktop / "share"]
    if os.path.lexists(desktop / "bin/neverd"):
        required.append(desktop / "bin/skills/neverd-cli/SKILL.md")
    for path in required:
        if not path.exists():
            raise FileNotFoundError(f"Desktop distribution is missing {path}")

    entries = [entry for entry in sorted(desktop.iterdir()) if entry.name != ".DS_Store"]
    apps = [entry.name for entry in entries if entry.name.endswith(".app") and entry.is_dir()]
    excluded = {"signature", "signatures", "bin/signature", "bin/signatures"}
    for app in apps:
        excluded.update((f"{app}/Contents/Resources/signature", f"{app}/Contents/MacOS/signature"))

    def is_excluded(relative: str) -> bool:
        return any(relative == item or relative.startswith(item + "/") for item in excluded)

    for entry in entries:
        if entry.name not in excluded:
            installed_path(entry.name)

    def ignore(directory: str, names: list[str]) -> list[str]:
        parent = Path(directory).relative_to(desktop)
        return [name for name in names if is_excluded((parent / name).as_posix())]

    root.mkdir(parents=True, exist_ok=False)
    root.chmod(0o755)
    for entry in entries:
        if is_excluded(entry.name):
            continue
        destination = root / installed_path(entry.name)
        destination.parent.mkdir(parents=True, exist_ok=True)
        if entry.is_symlink():
            destination.symlink_to(os.readlink(entry))
        elif entry.is_dir():
            shutil.copytree(entry, destination, symlinks=True, ignore=ignore)
        else:
            shutil.copy2(entry, destination)

    def relocate(origin: str, target: str) -> str | None:
        """Return the new relative target when a reference crosses mapped directories."""
        absolute = posixpath.normpath(posixpath.join(origin, target))
        if not contained(absolute):
            return None
        mapped = installed_path(absolute)
        replacement = posixpath.relpath(mapped, installed_path(origin) if origin else ".")
        return replacement

    # Copy only links whose targets remain; remap links between the desktop
    # distribution's top-level directories for the split installer layout.
    for entry in entries:
        if is_excluded(entry.name):
            continue
        sources = [entry]
        if entry.is_dir() and not entry.is_symlink():
            sources = []
            for directory, dirs, files in os.walk(entry):
                parent = Path(directory)
                dirs[:] = [name for name in dirs if not is_excluded((parent / name).relative_to(desktop).as_posix())]
                for name in dirs + files:
                    candidate = parent / name
                    if candidate.is_symlink() or entry.name == "bin":
                        sources.append(candidate)
        for source in sources:
            relative = source.relative_to(desktop).as_posix()
            destination = root / installed_path(relative)
            if source.is_symlink():
                target = os.readlink(source)
                if not os.path.isabs(target):
                    absolute = posixpath.normpath(posixpath.join(posixpath.dirname(relative), target))
                    if is_excluded(absolute):
                        destination.unlink()
                        continue
                    replacement = relocate(posixpath.dirname(relative), target)
                    if replacement is not None and replacement != posixpath.normpath(target):
                        destination.unlink()
                        destination.symlink_to(replacement)
                continue
            if relative.split("/", 1)[0] != "bin":
                continue
            if relative in {f"bin/{name}" for name in LAUNCHERS}:
                product = LAUNCHERS[source.name]
                mode = destination.stat().st_mode
                destination.chmod(mode | 0o200)
                destination.write_text(
                    f'#!/bin/sh\nexec "/Applications/{product}.app/Contents/MacOS/{product}" "$@"\n')
                destination.chmod(mode & 0o7777)
            elif macho(source):
                changed = False
                for option, values in (("-change", dependencies(destination)), ("-rpath", rpaths(destination))):
                    for value in dict.fromkeys(values):
                        for marker in ("@loader_path/", "@executable_path/"):
                            if not value.startswith(marker):
                                continue
                            parent = posixpath.dirname(relative)
                            absolute = posixpath.normpath(posixpath.join(parent, value[len(marker):]))
                            if contained(absolute) and absolute.split("/", 1)[0] in apps:
                                run("install_name_tool", option, value, "/" + installed_path(absolute), destination)
                                changed = True
                if changed:
                    flags = ["--entitlements", ENTITLEMENTS] if source.name in ("neverd", "neverd-worker", "neverd-mcp") else []
                    run("codesign", "--force", "--sign", "-", *flags, destination)

    # Removing signature data invalidates the bundle seal; all files are
    # Developer ID signed after staging.
    for app in apps:
        if any(os.path.lexists(desktop / app / "Contents" / subdir / "signature") for subdir in ("Resources", "MacOS")):
            sign_bundle(root / "Applications" / app, ENTITLEMENTS if app == "NeverD.app" else None)


def build_desktop(desktop: Path, version: str, package: Path, identifier: str = "dev.neversight.neverd") -> None:
    with tempfile.TemporaryDirectory(prefix="neverd-pkg-root-") as temporary:
        root = Path(temporary) / "root"
        stage_desktop(desktop, root)
        build(root, version, package, identifier)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--root", type=Path, help="prepared installer root containing Applications/")
    source.add_argument("--desktop", type=Path,
                        help="unsigned desktop distribution directory (extracted archive or CMake install prefix)")
    parser.add_argument("--stage-root", type=Path,
                        help="with --desktop, write a new installer root and stop so its contents can be signed")
    parser.add_argument("--version")
    parser.add_argument("--identifier", default="dev.neversight.neverd")
    parser.add_argument("package", type=Path, nargs="?", help="output .pkg, to be signed and notarized afterwards")
    args = parser.parse_args()
    if args.stage_root is not None:
        if args.desktop is None:
            parser.error("--stage-root requires --desktop")
        if args.package is not None:
            parser.error("--stage-root does not take an output package")
        stage_desktop(args.desktop, args.stage_root)
        return
    if args.version is None or args.package is None:
        parser.error("--version and the output package are required")
    if args.desktop is not None:
        if args.package.resolve().is_relative_to(args.desktop.resolve()):
            parser.error("the output package must be outside the desktop distribution")
        build_desktop(args.desktop, args.version, args.package, args.identifier)
    else:
        build(args.root, args.version, args.package, args.identifier)


if __name__ == "__main__":
    main()
