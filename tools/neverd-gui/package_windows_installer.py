#!/usr/bin/env python3
"""Build a Windows desktop NSIS installer from a desktop ZIP or install prefix."""

from __future__ import annotations

import argparse
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import urllib.request
import zipfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "scripts"))
from release_digest import sha256_file

ARCHES = {"x64": "x64", "x86_64": "x64", "amd64": "x64",
          "arm64": "arm64", "aarch64": "arm64"}
ARCHIVE_NAME = re.compile(r"neverd-(?P<version>.+)-windows-(?P<arch>x64|x86_64|amd64|arm64|aarch64)\.zip")
RESERVED = {"uninstall.exe", "neverd.ico", "neverd-installed-files.txt", "neverd-installer.ini"}
NSIS_URL = "https://downloads.sourceforge.net/project/nsis/NSIS%203/3.11/nsis-3.11.zip"
NSIS_SHA256 = "c7d27f780ddb6cffb4730138cd1591e841f4b7edb155856901cdf5f214394fa1"
NSIS_LIMIT = 2 ** 31


def nsis(value: str | Path) -> str:
    text = str(value)
    if any(char in text for char in "\r\n\x00"):
        raise ValueError(f"unsupported character in installer path: {text!r}")
    return text.replace("$", "$$").replace('"', '$\\"')


def normalize_arch(arch: str) -> str:
    try:
        return ARCHES[arch.lower()]
    except KeyError:
        raise ValueError(f"unsupported Windows installer architecture: {arch}") from None


def installer_name(version: str, arch: str) -> str:
    if not re.fullmatch(r"\d+\.\d+\.\d+(?:[-.+][A-Za-z0-9.-]+)?", version):
        raise ValueError(f"invalid release version: {version}")
    return f"neverd-{version}-windows-{normalize_arch(arch)}-setup.exe"


def numeric_version(version: str) -> str:
    parts = [int(part) for part in re.match(r"(\d+)\.(\d+)\.(\d+)", version).groups()]
    if any(part > 65535 for part in parts):
        raise ValueError(f"version cannot be stored in Windows version information: {version}")
    return ".".join(str(part) for part in parts) + ".0"


def find_makensis(explicit: str | None = None, cache: Path | None = None) -> str:
    if explicit:
        found = shutil.which(explicit)
        if not found:
            raise FileNotFoundError(f"NSIS compiler not found: {explicit}")
        return found
    found = shutil.which("makensis")
    if found:
        return found
    if os.name == "nt":
        for variable in ("ProgramFiles(x86)", "ProgramFiles", "ProgramW6432"):
            directory = os.environ.get(variable)
            if directory:
                candidate = Path(directory) / "NSIS" / "makensis.exe"
                if candidate.is_file():
                    return str(candidate)
        if cache is not None:
            cached = cache / "nsis-3.11" / "makensis.exe"
            if cached.is_file():
                return str(cached)
            cache.mkdir(parents=True, exist_ok=True)
            print(f"Downloading portable NSIS 3.11 into {cache}", file=sys.stderr)
            with tempfile.TemporaryDirectory(prefix="nsis-", dir=cache) as temporary:
                archive = Path(temporary) / "nsis.zip"
                with urllib.request.urlopen(NSIS_URL, timeout=60) as response, archive.open("wb") as output:
                    shutil.copyfileobj(response, output)
                if sha256_file(archive) != NSIS_SHA256:
                    raise ValueError("downloaded NSIS archive has an unexpected SHA-256")
                extracted = Path(temporary) / "extracted"
                with zipfile.ZipFile(archive) as zipped:
                    zipped.extractall(extracted)
                (extracted / "nsis-3.11").replace(cached.parent)
            return str(cached)
    raise FileNotFoundError(
        "NSIS compiler not found; install NSIS 3 (Windows: choco install nsis or winget install NSIS.NSIS; "
        "Linux: install the nsis package), or pass --makensis")


def extract_desktop(archive: Path, destination: Path) -> Path:
    seen: set[str] = set()
    with zipfile.ZipFile(archive) as zipped:
        for info in zipped.infolist():
            name = info.filename
            path = PurePosixPath(name)
            if (not path.parts or path.is_absolute() or ".." in path.parts or
                    "\\" in name or ":" in path.parts[0]):
                raise ValueError(f"invalid path in desktop ZIP: {name}")
            if stat.S_ISLNK(info.external_attr >> 16):
                raise ValueError(f"desktop ZIP contains a symbolic link: {name}")
            key = path.as_posix().casefold()
            if not info.is_dir():
                if key in seen:
                    raise ValueError(f"desktop ZIP contains a duplicate path: {name}")
                seen.add(key)
            target = destination.joinpath(*path.parts)
            if info.is_dir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                with zipped.open(info) as source, target.open("wb") as output:
                    shutil.copyfileobj(source, output, 1024 * 1024)
    return destination


def collect(root: Path) -> tuple[list[str], list[str], int]:
    files: list[str] = []
    directories: list[str] = []
    seen: set[str] = set()
    total = 0

    def is_link(path: Path) -> bool:
        if path.is_symlink():
            return True
        if os.name == "nt":
            attributes = path.lstat().st_file_attributes
            return bool(attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT)
        return False

    for directory, dirs, names in os.walk(root, followlinks=False):
        base = Path(directory)
        dirs.sort()
        for name in dirs + sorted(names):
            path = base / name
            relative = path.relative_to(root).as_posix()
            if is_link(path):
                raise ValueError(f"Windows installer cannot package a link: {relative}")
            if relative.casefold() in seen:
                raise ValueError(f"Windows paths collide: {relative}")
            seen.add(relative.casefold())
            if relative.casefold() in RESERVED:
                raise ValueError(f"desktop payload uses a reserved installer path: {relative}")
            nsis(relative)
            if path.is_dir():
                directories.append(relative)
            elif path.is_file():
                size = path.stat().st_size
                if size >= NSIS_LIMIT:
                    raise ValueError(f"file exceeds the NSIS 2 GiB limit: {relative}")
                files.append(relative)
                total += size
            else:
                raise ValueError(f"unsupported desktop payload entry: {relative}")

    for required in ("bin/neverd.exe", "bin/neverd-gui.exe"):
        if required not in files:
            raise ValueError(f"desktop distribution is missing {required}")
    if not any(name.startswith("bin/signature/") for name in files):
        raise ValueError("desktop distribution is missing bin/signature")
    return sorted(files), sorted(directories), total


def windows_path(relative: str) -> str:
    return "$INSTDIR" if relative in ("", ".") else "$INSTDIR\\" + nsis(relative.replace("/", "\\"))


def generate_payload(root: Path, files: list[str], directories: list[str]) -> tuple[str, str]:
    lines: list[str] = []
    by_directory: dict[str, list[str]] = {}
    for name in files:
        parent = PurePosixPath(name).parent.as_posix()
        by_directory.setdefault(parent, []).append(name)
    # Parent directories precede their children.
    for directory in [""] + sorted(directories, key=lambda item: (item.count("/"), item)):
        entries = by_directory.get(directory or ".", [])
        if not directory and not entries:
            continue
        lines.append(f'  SetOutPath "{windows_path(directory)}"')
        for name in entries:
            relative = PurePosixPath(name)
            # NSIS treats the source argument of File as a literal compile-time path.
            source = str(root.joinpath(*relative.parts))
            lines.append(f'  File "/oname={nsis(relative.name)}" "{source}"')
    manifest = "".join(f"F:{name}\n" for name in files)
    manifest += "".join(f"D:{name}\n" for name in directories)
    return "\n".join(lines) + "\n", manifest


def update_checksums(installer: Path) -> str:
    digest = sha256_file(installer)
    sums = installer.parent / "SHA256SUMS"
    previous = sums.read_text(encoding="utf-8") if sums.exists() else ""
    kept = [row for row in previous.splitlines()
            if row and not row.endswith("  " + installer.name)]
    sums.write_text("".join(row + "\n" for row in kept) + f"{digest}  {installer.name}\n",
                    encoding="utf-8")
    return digest


def build_installer(*, root: Path, version: str, arch: str, output: Path,
                    makensis: str | None = None, nsis_cache: Path | None = None) -> Path:
    root = root.resolve()
    arch = normalize_arch(arch)
    name = installer_name(version, arch)
    files, directories, total = collect(root)
    compiler = find_makensis(makensis, nsis_cache)
    output.mkdir(parents=True, exist_ok=True)
    output = output.resolve()
    if output == root or root in output.parents:
        raise ValueError("installer output directory must be outside the desktop payload")
    with tempfile.TemporaryDirectory(prefix="neverd-nsis-", dir=output) as temporary:
        work = Path(temporary)
        payload, manifest = generate_payload(root, files, directories)
        (work / "payload.nsh").write_text(payload, encoding="utf-8-sig")
        (work / "neverd-installed-files.txt").write_text(manifest, encoding="utf-8")
        # Windows PowerShell 5.1 recognizes UTF-8 scripts by their byte-order mark.
        (work / "windows_installer.ps1").write_text(
            (HERE / "windows_installer.ps1").read_text(encoding="utf-8"), encoding="utf-8-sig")
        icon = HERE / "resources" / "NeverD.ico"
        size_kb = max(1, (total + icon.stat().st_size + 1023) // 1024)
        temporary_installer = work / name
        definitions = {
            "OUTPUT": nsis(temporary_installer),
            "VERSION": version,
            "NUMERIC_VERSION": numeric_version(version),
            "ARCH": arch,
            "ICON": nsis(icon),
            "WORK": nsis(work),
            "SIZE_KB": str(size_kb),
        }
        command = [compiler, "-V2", "-WX", "-INPUTCHARSET", "UTF8"]
        command += [f"-D{key}={value}" for key, value in definitions.items()]
        if "bin/neverd-harness-gui.exe" in files:
            command.append("-DHAS_HARNESS")
        command.append(str(HERE / "windows_installer.nsi"))
        subprocess.run(command, check=True)
        if temporary_installer.stat().st_size >= NSIS_LIMIT:
            raise ValueError("installer exceeds the NSIS and GitHub release limit of 2 GiB")
        installer = output / name
        temporary_installer.replace(installer)
    digest = update_checksums(installer)
    print(installer)
    print(digest)
    return installer


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Windows desktop ZIP or extracted desktop install prefix")
    parser.add_argument("--version", help="Release ID; inferred from a desktop ZIP filename")
    parser.add_argument("--arch", help="x64 or arm64; inferred from a desktop ZIP filename")
    parser.add_argument("--output", type=Path, help="Output directory (default: beside a ZIP, or in a directory's parent)")
    parser.add_argument("--makensis", help="Path to the NSIS 3 compiler")
    parser.add_argument("--nsis-cache", type=Path,
                        help="Windows only: download and cache a verified portable NSIS here if NSIS is not installed")
    args = parser.parse_args(argv)
    try:
        source = args.source.resolve()
        version, arch = args.version, args.arch
        if source.is_file():
            match = ARCHIVE_NAME.fullmatch(source.name)
            if match and "-cli-" not in source.name:
                version = version or match.group("version")
                arch = arch or match.group("arch")
        if not version or not arch:
            raise ValueError("--version and --arch are required unless the input is a named Windows desktop ZIP")
        installer_name(version, arch)
        output = (args.output or source.parent).resolve()
        if source.is_dir():
            build_installer(root=source, version=version, arch=arch, output=output,
                            makensis=args.makensis, nsis_cache=args.nsis_cache)
        else:
            output.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryDirectory(prefix="neverd-windows-", dir=output) as temporary:
                root = extract_desktop(source, Path(temporary))
                build_installer(root=root, version=version, arch=arch, output=output,
                                makensis=args.makensis, nsis_cache=args.nsis_cache)
    except (OSError, ValueError, zipfile.BadZipFile, subprocess.CalledProcessError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
