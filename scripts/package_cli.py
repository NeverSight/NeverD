#!/usr/bin/env python3
"""Package a standalone NeverD CLI archive with the Harness terminal workspace."""

from __future__ import annotations

import argparse
import os
import platform
import re
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import zipfile
from pathlib import Path, PureWindowsPath

if __package__:
    from .release_digest import sha256_file
else:
    from release_digest import sha256_file


GUI_NAMES = {
    "neverd-gui",
    "neverd-gui.exe",
    "neverd-harness-gui",
    "neverd-harness-gui.exe",
    "neverd-qt",
    "neverd-qt.exe",
    "NeverD",
    "NeverD.exe",
    "NeverD Harness",
}
HARNESS_NAMES = {"neverd-harness", "neverd-harness.exe", "ndh", "ndh.exe", "ndh.cmd"}
CLI_NAMES = {
    "neverd",
    "neverd.exe",
    # The whole command line, which the light entry neverd becomes on Linux.
    "neverd-cli",
    "neverd-mcp",
    "neverd-mcp.exe",
    "neverd-worker",
    "neverd-worker.exe",
    "neverd-plugin-host",
    "neverd-plugin-host.exe",
    "neverd-web-mcp",
    "neverd-web-mcp.exe",
    "nd",
    "nd.cmd",
    "neverd-harness-tui",
    "neverd-harness-tui.exe",
    "neverd-harness-python",
    "neverd-harness-python.exe",
}
SYSTEM_PREFIXES = (
    "/usr/lib/",
    "/usr/lib64/",
    "/lib/",
    "/lib64/",
    "/System/",
    "/Library/Apple/",
)
QT_MARKERS = ("qt6", "qt5", "libqt", "qtcore", "qtgui", "qtwidgets", "qtnetwork")
PYTHON_MARKERS = ("libpython", "python3", "Python.framework")


def host_platform() -> str:
    system = platform.system().lower()
    machine = platform.machine().lower()
    arm = machine in {"arm64", "aarch64"}
    if system == "darwin":
        if not arm:
            raise SystemExit("standalone CLI packages support macOS arm64 only")
        return "macos-arm64"
    if system == "linux":
        return "linux-arm64" if arm else "linux-x86_64"
    if system == "windows":
        return "windows-arm64" if arm else "windows-x64"
    raise SystemExit(f"unsupported host platform: {system}-{machine}")


def archive_name(release_id: str, platform_id: str) -> str:
    suffix = ".zip" if platform_id.startswith("windows-") else ".tar.xz"
    return f"neverd-{release_id}-cli-{platform_id}{suffix}"


def payload_root_name(release_id: str, platform_id: str) -> str:
    return f"neverd-{release_id}-cli-{platform_id}"


def find_prefix(source: Path) -> Path:
    source = source.resolve()
    if (source / "bin" / "neverd").is_file() or (source / "bin" / "neverd.exe").is_file():
        return source
    if (source / "neverd").is_file() or (source / "neverd.exe").is_file():
        return source.parent if source.name == "bin" else source
    if (source / "NeverD.app").is_dir():
        return source
    raise FileNotFoundError(f"no neverd CLI under {source}")


def bin_dir(prefix: Path) -> Path:
    if (prefix / "bin").is_dir():
        return prefix / "bin"
    return prefix


def is_qt_name(name: str) -> bool:
    lower = name.lower()
    return any(marker in lower for marker in QT_MARKERS)


def is_gui_name(name: str) -> bool:
    return name in GUI_NAMES or name.endswith(".app")


def is_cli_executable(path: Path) -> bool:
    name = path.name
    if name in HARNESS_NAMES or is_gui_name(name) or is_qt_name(name):
        return False
    if name in CLI_NAMES:
        return True
    if path.suffix.lower() in {".dll", ".dylib", ".so", ".exe"} and name not in CLI_NAMES:
        return False
    return False


def magic(path: Path) -> bytes:
    try:
        with path.open("rb") as stream:
            return stream.read(4)
    except OSError:
        return b""


def is_macho(path: Path) -> bool:
    header = magic(path)
    return header in {
        b"\xfe\xed\xfa\xce",
        b"\xce\xfa\xed\xfe",
        b"\xfe\xed\xfa\xcf",
        b"\xcf\xfa\xed\xfe",
        b"\xca\xfe\xba\xbe",
        b"\xbe\xba\xfe\xca",
    }


def is_elf(path: Path) -> bool:
    return magic(path) == b"\x7fELF"


def is_pe(path: Path) -> bool:
    return magic(path)[:2] == b"MZ"


def is_python_runtime_library(path: str) -> bool:
    """Return True for CPython runtime libraries (libpython, pythonXY.dll, frameworks)."""
    parts = [part.lower() for part in Path(path.replace("\\", "/")).parts]
    name = parts[-1] if parts else ""
    if name.startswith("libpython") and (".so" in name or name.endswith(".dylib")):
        return True
    if name.startswith("python") and name.endswith(".dll"):
        return True
    return any(part.endswith(".framework") and "python" in part for part in parts)


def is_system_library(path: str) -> bool:
    # The Visual C++ runtime is redistributable and is not a Windows component.
    if is_msvc_runtime_library(path):
        return False
    # Distributions ship libpython under /usr/lib, but it is not part of the
    # base system (Debian 13 has no Python 3.12), so it must be bundled.
    if is_python_runtime_library(path):
        return False
    if path.startswith(SYSTEM_PREFIXES):
        return True
    lower = path.lower()
    if "windows\\system32" in lower or "windows/system32" in lower:
        return True
    name = Path(path).name.lower()
    return name in {
        "libc.so.6",
        "libm.so.6",
        "libdl.so.2",
        "libpthread.so.0",
        "librt.so.1",
        "ld-linux-x86-64.so.2",
        "ld-linux-aarch64.so.1",
        "linux-vdso.so.1",
    }


def run_text(command: list[str]) -> str:
    try:
        result = subprocess.run(command, check=False, capture_output=True, text=True)
    except OSError:
        return ""
    return result.stdout


def macho_dependencies(path: Path) -> list[str]:
    output = run_text(["otool", "-L", str(path)])
    deps = []
    for line in output.splitlines()[1:]:
        item = line.strip().split(" ", 1)[0]
        if item:
            deps.append(item)
    return deps


def macho_rpaths(path: Path) -> list[str]:
    output = run_text(["otool", "-l", str(path)])
    rpaths = []
    pending = False
    for line in output.splitlines():
        stripped = line.strip()
        if stripped.startswith("cmd ") and "LC_RPATH" in stripped:
            pending = True
            continue
        if pending and stripped.startswith("path "):
            rpaths.append(stripped.split(" ", 1)[1].split(" (")[0])
            pending = False
    return rpaths


def elf_identity(path: Path) -> tuple[int, int] | None:
    """Return (ELF class, e_machine) without executing or loading the file."""
    try:
        with path.open("rb") as stream:
            header = stream.read(20)
    except OSError:
        return None
    if len(header) < 20 or header[:4] != b"\x7fELF":
        return None
    order = "little" if header[5] == 1 else "big"
    return header[4], int.from_bytes(header[18:20], order)


def elf_host_machine() -> int | None:
    machine = platform.machine().lower()
    if machine in {"x86_64", "amd64"}:
        return 62
    if machine in {"aarch64", "arm64"}:
        return 183
    return None


def readelf_dynamic(path: Path) -> str:
    for tool in ("readelf", "llvm-readelf"):
        executable = shutil.which(tool)
        if executable:
            output = run_text([executable, "-d", str(path)])
            if "Dynamic section" in output or "NEEDED" in output:
                return output
    return ""


def elf_needed(path: Path) -> list[str]:
    needed = []
    for line in readelf_dynamic(path).splitlines():
        if "(NEEDED)" in line and "[" in line and "]" in line:
            needed.append(line.split("[", 1)[1].split("]", 1)[0])
    return needed


def elf_runpaths(path: Path) -> list[str]:
    paths = []
    for line in readelf_dynamic(path).splitlines():
        if ("(RPATH)" in line or "(RUNPATH)" in line) and "[" in line and "]" in line:
            paths.extend(line.split("[", 1)[1].split("]", 1)[0].split(":"))
    return [item for item in paths if item]


def ldd_dependencies(path: Path) -> list[tuple[str, str | None]]:
    """Return (soname, resolved path or None) pairs reported by ldd."""
    output = run_text(["ldd", str(path)])
    deps = []
    for line in output.splitlines():
        stripped = line.strip()
        if "=>" in stripped:
            soname, rhs = (part.strip() for part in stripped.split("=>", 1))
            lib = rhs.split(" ", 1)[0]
            deps.append((soname, lib if lib.startswith("/") else None))
        elif stripped.startswith("/"):
            lib = stripped.split(" ", 1)[0]
            deps.append((Path(lib).name, lib))
    return deps


def elf_dependencies(path: Path) -> list[str]:
    """Return DT_NEEDED sonames, falling back to ldd when readelf is unavailable.

    Sonames (not ldd paths) are returned so callers can resolve them against the
    staged/build search directories; ldd cannot inspect foreign-architecture
    binaries and resolves copied binaries against the host instead.
    """
    needed = elf_needed(path)
    if needed:
        return needed
    return [soname for soname, _ in ldd_dependencies(path)]


def compatible_elf(candidate: Path, owner_identity: tuple[int, int] | None) -> bool:
    identity = elf_identity(candidate)
    if identity is None:
        return False
    return owner_identity is None or identity == owner_identity


def elf_search_dirs(owner: Path, search: list[Path]) -> list[Path]:
    identity = elf_identity(owner)
    dirs = [owner.parent]
    for item in elf_runpaths(owner):
        for origin in {str(owner.parent)}:
            expanded = item.replace("${ORIGIN}", origin).replace("$ORIGIN", origin)
            if not expanded.startswith("$") and Path(expanded).is_absolute():
                dirs.append(Path(expanded))
    dirs.extend(search)
    # Host system directories are only valid for binaries of the host architecture.
    if identity is not None and identity[1] == elf_host_machine() and identity[0] == 2:
        triplet = {62: "x86_64-linux-gnu", 183: "aarch64-linux-gnu"}.get(identity[1])
        for base in ("/lib", "/usr/lib", "/lib64", "/usr/lib64", "/usr/local/lib"):
            dirs.append(Path(base))
            if triplet:
                dirs.append(Path(base) / triplet)
    result = []
    for directory in dirs:
        if directory not in result:
            result.append(directory)
    return result


def resolve_elf_dependency(soname: str, owner: Path, search: list[Path],
                           ldd_map: dict[str, str] | None = None) -> Path | None:
    identity = elf_identity(owner)
    name = Path(soname).name
    if soname.startswith("/") or "/" in soname:
        candidate = Path(soname)
        if not candidate.is_absolute():
            candidate = owner.parent / candidate
        if candidate.exists() and compatible_elf(candidate, identity):
            return Path(os.path.abspath(candidate))
    for directory in elf_search_dirs(owner, search):
        candidate = directory / name
        if candidate.exists() and compatible_elf(candidate, identity):
            return Path(os.path.abspath(candidate))
    if ldd_map and name in ldd_map:
        candidate = Path(ldd_map[name])
        if candidate.exists() and compatible_elf(candidate, identity):
            return Path(os.path.abspath(candidate))
    return None


WINDOWS_PE_MACHINES = {"windows-x64": 0x8664, "windows-arm64": 0xAA64}
MSVC_RUNTIME_DLL = re.compile(
    r"(?:msvcp|vcruntime|msvcr|concrt|vcomp|vcamp)\d+(?:_[a-z0-9_]+)?\.dll",
    re.IGNORECASE)


def is_msvc_runtime_library(path: str) -> bool:
    return bool(MSVC_RUNTIME_DLL.fullmatch(PureWindowsPath(path).name))


def pe_machine(path: Path) -> int | None:
    """Return the COFF Machine field, or None for a non-PE file."""
    try:
        with path.open("rb") as stream:
            dos = stream.read(64)
            if len(dos) < 64 or dos[:2] != b"MZ":
                return None
            stream.seek(struct.unpack_from("<I", dos, 0x3C)[0])
            header = stream.read(6)
    except OSError:
        return None
    if len(header) != 6 or header[:4] != b"PE\0\0":
        return None
    return struct.unpack_from("<H", header, 4)[0]


def pe_dependencies(path: Path) -> list[str]:
    """Read normal and delay-loaded DLL imports without external tools."""
    try:
        with path.open("rb") as stream:
            def read_at(offset: int, size: int) -> bytes:
                stream.seek(offset)
                data = stream.read(size)
                if len(data) != size:
                    raise ValueError(f"truncated PE file: {path}")
                return data

            dos = stream.read(64)
            if len(dos) < 64 or dos[:2] != b"MZ":
                return []
            pe = struct.unpack_from("<I", dos, 0x3C)[0]
            header = read_at(pe, 24)
            if header[:4] != b"PE\0\0":
                return []
            section_count = struct.unpack_from("<H", header, 6)[0]
            optional_size = struct.unpack_from("<H", header, 20)[0]
            optional = read_at(pe + 24, optional_size)
            if len(optional) < 2:
                raise ValueError(f"PE file has no optional header: {path}")
            optional_magic = struct.unpack_from("<H", optional)[0]
            if optional_magic == 0x20B:
                directory_offset = 112
                image_base = struct.unpack_from("<Q", optional, 24)[0]
            elif optional_magic == 0x10B:
                directory_offset = 96
                image_base = struct.unpack_from("<I", optional, 28)[0]
            else:
                raise ValueError(f"unsupported PE optional header: {path}")
            if len(optional) < directory_offset:
                raise ValueError(f"truncated PE optional header: {path}")
            directory_count = struct.unpack_from("<I", optional, directory_offset - 4)[0]
            header_size = struct.unpack_from("<I", optional, 60)[0]
            sections = read_at(pe + 24 + optional_size, section_count * 40)

            def file_offset(rva: int) -> int:
                for index in range(section_count):
                    virtual_size, address, raw_size, raw_offset = struct.unpack_from(
                        "<IIII", sections, index * 40 + 8)
                    if address <= rva < address + max(virtual_size, raw_size):
                        if rva - address >= raw_size:
                            break
                        return raw_offset + rva - address
                if rva < header_size:
                    return rva
                raise ValueError(f"PE import RVA 0x{rva:x} is outside file data: {path}")

            deps: list[str] = []
            for index, descriptor_size, name_offset in ((1, 20, 12), (13, 32, 4)):
                if directory_count <= index:
                    continue
                entry = directory_offset + index * 8
                if entry + 8 > len(optional):
                    raise ValueError(f"truncated PE data directories: {path}")
                rva, size = struct.unpack_from("<II", optional, entry)
                if not rva or not size:
                    continue
                for position in range(0, size - descriptor_size + 1, descriptor_size):
                    descriptor = read_at(file_offset(rva + position), descriptor_size)
                    if not any(descriptor):
                        break
                    name_rva = struct.unpack_from("<I", descriptor, name_offset)[0]
                    if index == 13 and not (struct.unpack_from("<I", descriptor)[0] & 1):
                        name_rva -= image_base
                    stream.seek(file_offset(name_rva))
                    name = bytearray()
                    while True:
                        byte = stream.read(1)
                        if not byte:
                            raise ValueError(f"truncated PE import name: {path}")
                        if byte == b"\0":
                            break
                        name.extend(byte)
                    decoded = name.decode("ascii")
                    if decoded not in deps:
                        deps.append(decoded)
            return deps
    except (struct.error, UnicodeDecodeError) as error:
        raise ValueError(f"invalid PE imports in {path}: {error}") from error


def msvc_redist_directories(roots: list[Path], machine: int) -> list[Path]:
    """Return release CRT and OpenMP directories for one PE architecture."""
    arch = {0x8664: "x64", 0xAA64: "arm64"}.get(machine)
    if arch is None:
        return []
    result: list[Path] = []
    for root in roots:
        directory = root / arch
        if not directory.is_dir():
            continue
        for child in sorted(directory.iterdir()):
            name = child.name.lower()
            if (child.is_dir() and name.startswith("microsoft.vc")
                    and name.endswith((".crt", ".openmp")) and child not in result):
                result.append(child)
    return result


def installed_msvc_runtime_dirs(machine: int) -> list[Path]:
    """Locate Visual Studio redistributables when packaging directly on Windows."""
    versions: list[Path] = []
    redist = os.environ.get("VCToolsRedistDir")
    if redist:
        versions.append(Path(redist))
    if platform.system().lower() != "windows":
        return msvc_redist_directories(versions, machine)

    installations: list[Path] = []
    for variable in ("VCINSTALLDIR",):
        value = os.environ.get(variable)
        if value:
            installations.append(Path(value))
    vs = os.environ.get("VSINSTALLDIR")
    if vs:
        installations.append(Path(vs) / "VC")

    program_dirs = []
    for variable in ("ProgramFiles(x86)", "ProgramFiles"):
        value = os.environ.get(variable)
        if value and Path(value) not in program_dirs:
            program_dirs.append(Path(value))
    for base in program_dirs:
        vswhere = base / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
        if vswhere.is_file():
            output = run_text([str(vswhere), "-products", "*", "-sort",
                               "-property", "installationPath"])
            installations.extend(Path(line.strip()) / "VC"
                                 for line in output.splitlines() if line.strip())
            break
    for base in program_dirs:
        installations.extend(sorted((base / "Microsoft Visual Studio").glob("*/*/VC"),
                                    reverse=True))

    for installation in dict.fromkeys(installations):
        root = installation / "Redist" / "MSVC"
        if not root.is_dir():
            continue
        numeric = [path for path in root.iterdir()
                   if path.is_dir() and re.fullmatch(r"\d+(?:\.\d+)*", path.name)]
        numeric.sort(key=lambda path: tuple(int(part) for part in path.name.split(".")),
                     reverse=True)
        versions.extend(numeric)
    return msvc_redist_directories(list(dict.fromkeys(versions)), machine)


def resolve_pe_dependency(raw: str, search: list[Path], machine: int | None,
                          listings: dict[Path, dict[str, Path]]) -> Path | None:
    if machine is None:
        return None
    name = PureWindowsPath(raw).name
    lower = name.lower()
    for directory in search:
        if directory not in listings:
            entries: dict[str, Path] = {}
            try:
                with os.scandir(directory) as iterator:
                    for entry in iterator:
                        if entry.name.lower().endswith(".dll"):
                            entries[entry.name.lower()] = directory / entry.name
            except (FileNotFoundError, NotADirectoryError):
                pass
            listings[directory] = entries
        candidate = listings[directory].get(lower)
        if candidate is not None and candidate.is_file() and pe_machine(candidate) == machine:
            return candidate.resolve()
    return None


def resolve_dependency(raw: str, owner: Path, search: list[Path]) -> Path | None:
    # Preserve the basename from the Mach-O load command. copy2 follows the
    # final link, but dyld must still find e.g. libicuuc.77.dylib, not .77.1.
    if raw.startswith("@loader_path/"):
        candidates = [owner.parent / raw.removeprefix("@loader_path/")]
    elif raw.startswith("@rpath/"):
        relative = raw.removeprefix("@rpath/")
        candidates = [root / relative for root in (owner.parent, *search)]
    else:
        path = Path(raw)
        candidates = [path, *(root / path.name for root in search)]
    for candidate in candidates:
        if candidate.is_file():
            return candidate.parent.resolve() / candidate.name
    return None


def collect_runtime(binaries: list[Path], search: list[Path], *,
                    msvc_runtime_dirs: list[Path] | None = None,
                    windows_machine: int | None = None,
                    discover_msvc: bool = False,
                    allow_qt: bool = False) -> list[Path]:
    def excluded_qt(name: str) -> bool:
        return not allow_qt and is_qt_name(name)

    def excluded_system(path: str) -> bool:
        if allow_qt and is_qt_name(Path(path).name):
            return False
        return is_system_library(path)

    found: dict[Path, Path] = {}
    queue = list(binaries)
    seen: set[Path] = set()
    pe_listings: dict[Path, dict[str, Path]] = {}
    discovered_msvc: dict[int, list[Path]] = {}
    missing_msvc: set[str] = set()
    while queue:
        current = queue.pop()
        # Keep symlink names (SONAMEs such as libfoo.so.1 -> libfoo.so.1.2).
        resolved = (Path(os.path.abspath(current)) if is_elf(current)
                    else current.resolve())
        if resolved in seen or not resolved.exists():
            continue
        seen.add(resolved)
        if excluded_qt(resolved.name):
            continue
        deps: list[str] = []
        if is_macho(resolved):
            deps = macho_dependencies(resolved)
            search = [*search, resolved.parent, *[
                Path(item.replace("@loader_path", str(resolved.parent)))
                for item in macho_rpaths(resolved)
                if not item.startswith("@")
            ]]
        elif is_elf(resolved):
            ldd_map = {soname: lib for soname, lib in ldd_dependencies(resolved) if lib}
            for soname in elf_dependencies(resolved):
                if excluded_system(soname) or excluded_qt(Path(soname).name):
                    continue
                located = resolve_elf_dependency(soname, resolved, search, ldd_map)
                if located is None or excluded_system(str(located)):
                    continue
                if excluded_qt(located.name):
                    continue
                found[located] = located
                queue.append(located)
            continue
        elif is_pe(resolved):
            machine = windows_machine if windows_machine is not None else pe_machine(resolved)
            if machine is None:
                continue
            for raw in pe_dependencies(resolved):
                name = PureWindowsPath(raw).name
                lower = name.lower()
                if (is_system_library(raw) or excluded_qt(name)
                        or lower.startswith(("api-ms-", "ext-ms-"))):
                    continue
                msvc = is_msvc_runtime_library(name)
                directories = [resolved.parent, *search]
                if msvc and msvc_runtime_dirs:
                    directories.extend(msvc_runtime_dirs)
                located = resolve_pe_dependency(name, list(dict.fromkeys(directories)),
                                                machine, pe_listings)
                if located is None and msvc and discover_msvc:
                    if machine not in discovered_msvc:
                        discovered_msvc[machine] = installed_msvc_runtime_dirs(machine)
                    located = resolve_pe_dependency(name, discovered_msvc[machine],
                                                    machine, pe_listings)
                if located is None:
                    if msvc and discover_msvc:
                        missing_msvc.add(name)
                    continue
                if excluded_system(str(located)) or excluded_qt(located.name):
                    continue
                found[located] = located
                queue.append(located)
            continue
        for raw in deps:
            if excluded_system(raw) or excluded_qt(Path(raw).name):
                continue
            located = resolve_dependency(raw, resolved, search)
            if located is None or excluded_system(str(located)):
                continue
            if excluded_qt(located.name):
                continue
            found[located] = located
            queue.append(located)
    if missing_msvc:
        raise SystemExit(
            "cannot find matching-architecture MSVC runtime DLLs: "
            + ", ".join(sorted(missing_msvc, key=str.lower))
            + "; pass --msvc-runtime-dir with the target architecture's redistributable directory")
    return sorted(found.values())


def is_linux_shared_library(path: Path) -> bool:
    name = path.name
    return is_elf(path) and (".so." in name or name.endswith(".so"))


def prune_unreachable_linux_libraries(dest_bin: Path, search: list[Path]) -> None:
    """Drop shared libraries copied from the build tree that no CLI binary loads.

    The build directory keeps every library next to the binaries, including
    libraries only the Qt GUI/Harness use (for example ICU), so copying all
    shared libraries would ship unused ones.
    """
    roots = [path for path in dest_bin.iterdir()
             if path.is_file() and not path.is_symlink() and is_cli_executable(path)]
    roots.extend(dest_bin.glob("python/lib/python3.*/lib-dynload/*.so"))
    terminal = (dest_bin / "neverd-harness-tui").is_file()
    if terminal:
        roots.append(dest_bin / "neverd-harness")
        roots.extend(path for path in (dest_bin / "qt-plugins").rglob("*") if path.is_file())
        # Qt loads OpenSSL dynamically from its TLS plugin.
        roots.extend(path for path in dest_bin.glob("libssl.so*") if path.is_file())
    reachable = {Path(os.path.abspath(path))
                 for path in collect_runtime(roots, search, allow_qt=terminal)}
    reachable_names = {path.name for path in reachable}
    resolved_reachable: set[Path] | None = None
    for path in sorted(dest_bin.iterdir()):
        if path.is_dir() or not is_linux_shared_library(path):
            continue
        if path.name == "libneverd.so" or is_python_runtime_library(path.name):
            continue
        if Path(os.path.abspath(path)) in reachable or path.name in reachable_names:
            continue
        if resolved_reachable is None:
            resolved_reachable = {item.resolve() for item in reachable}
        if path.resolve() in resolved_reachable:
            continue
        path.unlink()


def python_framework_for(library: Path) -> Path | None:
    for parent in library.parents:
        if parent.name == "Python.framework" or (
                parent.suffix == ".framework" and "python" in parent.name.lower()):
            return parent
    return None


def copy_python_runtime(destination_bin: Path, libraries: list[Path]) -> None:
    for library in libraries:
        text = str(library)
        if not any(marker.lower() in text.lower() or marker.lower() in library.name.lower()
                   for marker in PYTHON_MARKERS):
            continue
        framework = python_framework_for(library)
        if framework and framework.is_dir():
            dest = destination_bin / framework.name
            if not dest.exists():
                # The CLI embeds CPython. Tcl/Tk and tkinter are unused, and
                # the python.org Tcl framework cannot be ad-hoc signed because
                # it carries unsigned scripts beside the Mach-O image.
                shutil.copytree(
                    framework, dest, symlinks=True,
                    ignore=shutil.ignore_patterns(
                        "test", "tests", "idlelib", "tkinter", "turtledemo",
                        "__pycache__", "*.pyc", "Tcl.framework", "Tk.framework",
                        "_tkinter*"))
            continue
        if library.suffix in {".dylib", ".so"} or "python" in library.name.lower():
            target = destination_bin / library.name
            if not target.exists():
                shutil.copy2(library, target)


def macos_architectures(path: Path) -> list[str]:
    lipo = shutil.which("lipo")
    if not lipo:
        return []
    result = subprocess.run([lipo, "-archs", str(path)], capture_output=True, text=True)
    if result.returncode:
        return []
    return result.stdout.split()


def thin_macos_python_runtime(framework: Path, arch: str) -> None:
    """Keep only the CLI target slice and drop images that cannot run on it."""
    if not framework.is_dir():
        return
    lipo = shutil.which("lipo")
    if not lipo:
        raise SystemExit("lipo is required to thin the macOS Python runtime")
    for path in sorted(framework.rglob("*")):
        if path.is_symlink() or not path.is_file():
            continue
        archs = macos_architectures(path)
        if not archs:
            continue
        if arch not in archs:
            path.unlink()
            continue
        if archs == [arch]:
            continue
        temporary = path.with_name(path.name + ".thin")
        subprocess.run([lipo, "-thin", arch, str(path), "-output", str(temporary)],
                       check=True, capture_output=True)
        temporary.replace(path)
    for path in sorted(framework.rglob("*"), reverse=True):
        if path.is_symlink() and not path.exists():
            path.unlink()


def copy_python_support(prefix: Path, payload: Path) -> None:
    """Relocate the SDK and its sibling official processor with the CLI engine."""
    for root in (bin_dir(prefix), prefix / "lib", prefix / "lib64",
                 prefix / "NeverD.app/Contents/Resources", prefix, prefix / "share/neverd"):
        if not (root / "sdk").is_dir():
            continue
        destination = payload / "bin"
        if not (destination / "sdk").exists():
            shutil.copytree(root / "sdk", destination / "sdk", symlinks=True)
        # Never ship the rest of a user's plugin directory with the CLI.
        plugin = Path("plugins/architectures/zenella")
        if (root / plugin / "zenella.py").is_file():
            shutil.copytree(root / plugin, destination / plugin,
                            ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
        return


def bundled_loader_path(binary: Path, dep: str, payload_bin: Path) -> str | None:
    name = Path(dep).name
    framework = qt_framework(Path(dep))
    if framework is not None:
        relative = Path(dep).relative_to(framework)
        bundled = payload_bin / framework.name / relative
        if bundled.exists():
            return "@rpath/" + (Path(framework.name) / relative).as_posix()
    if terminal_nested(binary, payload_bin):
        bundled = payload_bin / name
        if bundled.is_file() and not is_system_library(dep):
            parent = binary.resolve().parent
            return "@loader_path/" + Path(os.path.relpath(bundled, parent)).as_posix()
    framework = python_framework_for(Path(dep))
    if framework is not None:
        relative = Path(dep).resolve().relative_to(framework.resolve())
        candidate = payload_bin / framework.name / relative
        if candidate.exists():
            if binary.parent.resolve() == payload_bin.resolve():
                return f"@loader_path/{framework.name}/{relative.as_posix()}"
            return f"@rpath/{framework.name}/{relative.as_posix()}"
    # An installed desktop command can point into its sibling NeverD.app.
    # The standalone hosts and their dylibs now share a flat bin directory.
    if (payload_bin / name).is_file() and (
            binary.parent == payload_bin or not dep.startswith("@loader_path/")):
        return f"@loader_path/{name}"
    return None


def rewrite_macos(binary: Path, payload_bin: Path) -> None:
    if not is_macho(binary):
        return
    for dep in macho_dependencies(binary):
        replacement = bundled_loader_path(binary, dep, payload_bin)
        if replacement and dep != replacement:
            subprocess.run(
                ["install_name_tool", "-change", dep, replacement, str(binary)],
                check=False, capture_output=True)
    framework = qt_framework(binary) if terminal_nested(binary, payload_bin) else None
    if framework is not None:
        ident = "@rpath/" + binary.relative_to(payload_bin).as_posix()
        subprocess.run(["install_name_tool", "-id", ident, str(binary)],
                       check=False, capture_output=True)
    elif binary.suffix == ".dylib" or binary.name.endswith(".dylib") or binary.name == "Python":
        ident = f"@loader_path/{binary.name}"
        try:
            relative = binary.resolve().relative_to(payload_bin.resolve())
            if "Python.framework" in relative.parts:
                ident = f"@rpath/{relative.as_posix()}"
        except ValueError:
            pass
        subprocess.run(
            ["install_name_tool", "-id", ident, str(binary)],
            check=False, capture_output=True)
    rpaths = macho_rpaths(binary)
    local = "@loader_path"
    nested = terminal_nested(binary, payload_bin)
    if nested:
        local += "/" + Path(os.path.relpath(payload_bin.resolve(), binary.resolve().parent)).as_posix()
    for search in rpaths:
        if ((search.startswith("/") and not search.startswith(SYSTEM_PREFIXES))
                or "NeverD.app" in Path(search).parts
                or "NeverD Harness.app" in Path(search).parts
                or (nested and search != local)
                or (not nested and search != "@loader_path" and search.startswith("@loader_path/")
                    and binary.name in {"neverd-harness-tui", "neverd-harness", "neverd-harness-python"})):
            subprocess.run(["install_name_tool", "-delete_rpath", search, str(binary)],
                           check=True, capture_output=True)
    if local not in rpaths:
        subprocess.run(["install_name_tool", "-add_rpath", local, str(binary)],
                       check=False, capture_output=True)


def sign_macos(path: Path) -> None:
    if not is_macho(path) or not shutil.which("codesign"):
        return
    # Repairing load commands invalidates the original signature. Keep the
    # engine host's existing entitlements (e.g. HVF), never add them to a
    # build without them or to a runtime library.
    command = ["codesign", "--force", "--sign", "-"]
    if path.name in {"neverd", "neverd-worker", "neverd-mcp"}:
        command.append("--preserve-metadata=entitlements")
    result = subprocess.run([*command, str(path)], capture_output=True, text=True)
    if result.returncode:
        raise SystemExit(f"cannot sign {path}: {result.stderr.strip()}")


def rewrite_linux(binary: Path) -> None:
    if not is_elf(binary) or not shutil.which("patchelf"):
        return
    # What names the system's libraries alone, as the light entry does, needs
    # no search path. Adding one gives its start a segment more, and a static
    # program, which names no library, no longer runs with it.
    needed = run_text(["patchelf", "--print-needed", str(binary)]).split()
    if all(is_system_library(name) for name in needed):
        return
    # Preserve the desktop engine's private interpreter lookup order.
    private = binary.name == "libneverd.so" and (binary.parent / "python/lib").is_dir()
    priority = ["--force-rpath"] if private else []
    subprocess.run(["patchelf", *priority, "--set-rpath", "$ORIGIN", str(binary)],
                   check=private, capture_output=True)


def runnable_on_host(binary: Path) -> bool:
    """Cross-built ELF programs cannot run on a host with another machine type."""
    identity = elf_identity(binary)
    host = elf_host_machine()
    if identity is None or host is None:
        return True
    return identity[1] == host


def verify_standalone(payload: Path, platform_id: str) -> None:
    binary = payload / "bin" / ("neverd.exe" if platform_id.startswith("windows-") else "neverd")
    programs = [binary]
    if platform_id.startswith("linux-"):
        # The program that neverd becomes for most commands.
        programs.append(payload / "bin" / "neverd-cli")
    for program in programs:
        if not program.is_file():
            raise SystemExit(f"packaged CLI is missing {program}")
    if (payload / "signature").exists() or (payload / "bin" / "signature").exists():
        raise SystemExit("CLI package must not include signature/")
    for path in payload.rglob("*"):
        if path.name in {"Tcl.framework", "Tk.framework"} or path.name.startswith("_tkinter"):
            raise SystemExit(f"CLI package must not include unused Python GUI runtime {path}")
    windows = platform_id.startswith("windows-")
    suffix = ".exe" if windows else ""
    dest_bin = payload / "bin"
    terminal = (dest_bin / ("neverd-harness-tui" + suffix)).is_file()
    banned_names = HARNESS_NAMES | {"neverd-gui", "neverd-gui.exe",
                                    "neverd-harness-gui", "neverd-harness-gui.exe",
                                    "NeverD.app", "NeverD Harness.app"}
    if terminal:
        banned_names = banned_names - {"neverd-harness" + suffix}
        for name in ("neverd-harness", "neverd-harness-python"):
            if not (dest_bin / (name + suffix)).is_file():
                raise FileNotFoundError(f"packaged CLI terminal workspace is missing {name + suffix}")
        alias = dest_bin / ("ndh-tui.cmd" if windows else "ndh-tui")
        if not alias.is_file():
            raise FileNotFoundError(f"packaged CLI terminal workspace is missing {alias.name}")
        if not windows and (not alias.is_symlink() or os.readlink(alias) != "neverd-harness-tui"):
            raise SystemExit("packaged ndh-tui must link to neverd-harness-tui")
    for banned in sorted(banned_names):
        for path in (payload / banned, payload / "bin" / banned):
            if path.exists() or path.is_symlink():
                raise SystemExit(f"CLI package must not include {banned}")
    if not terminal:
        for path in payload.rglob("*"):
            if is_qt_name(path.name):
                raise SystemExit(f"CLI package must not include Qt file {path}")
    if is_macho(binary):
        deps = macho_dependencies(binary)
        for dep in deps:
            if is_qt_name(Path(dep).name):
                raise SystemExit(f"packaged neverd still links Qt: {dep}")
            if dep.startswith("/") and not is_system_library(dep) and "Python.framework" not in dep:
                located = payload / "bin" / Path(dep).name
                if not located.exists() and not dep.startswith("/usr/lib") and not dep.startswith("/System"):
                    # Absolute Homebrew paths must have been rewritten.
                    if "libpython" in dep or dep.endswith("libneverd.dylib"):
                        raise SystemExit(f"packaged neverd has an unresolved dependency: {dep}")
        rpaths = macho_rpaths(binary)
        if "@loader_path" not in rpaths and not any(dep.startswith("@loader_path/") for dep in deps):
            # neverd itself may use @loader_path in LC_LOAD_DYLIB without LC_RPATH.
            if not any("@loader_path" in dep or dep.startswith("@rpath/") for dep in deps):
                pass
    if terminal and platform_id.startswith(("macos-", "linux-")):
        env = os.environ.copy()
        for key in ("DYLD_LIBRARY_PATH", "DYLD_FRAMEWORK_PATH", "LD_LIBRARY_PATH",
                    "QT_PLUGIN_PATH", "QML2_IMPORT_PATH"):
            env.pop(key, None)
        for name in ("neverd-harness-tui", "ndh-tui", "neverd-harness"):
            program = dest_bin / name
            if os.access(program, os.X_OK) and runnable_on_host(program.resolve()):
                result = subprocess.run([str(program), "--help"], capture_output=True, text=True, env=env)
                if result.returncode != 0:
                    raise SystemExit(
                        f"packaged {name} failed to run standalone:" + chr(10)
                        + result.stdout + result.stderr)
    if (platform_id.startswith(("macos-", "linux-")) and os.access(binary, os.X_OK)
            and runnable_on_host(binary)):
        env = os.environ.copy()
        env.pop("DYLD_LIBRARY_PATH", None)
        env.pop("LD_LIBRARY_PATH", None)
        result = subprocess.run([str(binary), "--help"], capture_output=True, text=True, env=env)
        if result.returncode != 0:
            raise SystemExit(
                "packaged neverd failed to run standalone:\n"
                + result.stdout + result.stderr)


def cmake_cache_value(prefix: Path, names: tuple[str, ...]) -> dict[str, str]:
    cache = prefix / "CMakeCache.txt"
    values: dict[str, str] = {}
    if cache.is_file():
        for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
            if not line or line.startswith(("#", "//")) or "=" not in line or ":" not in line:
                continue
            key = line.split(":", 1)[0]
            if key in names:
                values[key] = line.split("=", 1)[1]
    return values


def qt_framework(path: Path) -> Path | None:
    for index, part in enumerate(path.parts):
        if part.startswith("Qt") and part.endswith(".framework"):
            return Path(*path.parts[:index + 1])
    return None


def stage_terminal(prefix: Path, payload: Path, platform_id: str) -> Path | None:
    """Copy the terminal workspace and the Harness processes it starts."""
    windows = platform_id.startswith("windows-")
    suffix = ".exe" if windows else ""
    source = bin_dir(prefix)
    dest = payload / "bin"
    tui = source / ("neverd-harness-tui" + suffix)
    if not tui.is_file():
        cache = cmake_cache_value(prefix, ("NEVERD_HARNESS_ENABLED",))
        if (cache.get("NEVERD_HARNESS_ENABLED", "").upper() in {"ON", "TRUE", "1", "YES"}
                or (source / ("neverd-harness" + suffix)).is_file()
                and (prefix / "share").is_dir()):
            raise FileNotFoundError(
                f"CLI package requires {tui}; build neverd-harness-tui or pass --tui-source")
        return None
    machine = WINDOWS_PE_MACHINES.get(platform_id)
    for name in ("neverd-harness-tui", "neverd-harness", "neverd-harness-python"):
        program = source / (name + suffix)
        if not program.is_file():
            raise FileNotFoundError(f"CLI terminal workspace requires {program}")
        if machine is not None:
            actual = pe_machine(program)
            if actual is not None and actual != machine:
                raise SystemExit(
                    f"{program.name} has PE machine 0x{actual:04x}, expected 0x{machine:04x}")
        shutil.copy2(program, dest / program.name)
    alias = dest / ("ndh-tui.cmd" if windows else "ndh-tui")
    if os.path.lexists(alias):
        alias.unlink()
    if windows:
        alias.write_bytes(b'@"%~dp0neverd-harness-tui.exe" %*\r\n')
    else:
        alias.symlink_to("neverd-harness-tui")
    return prefix


QT_TERMINAL_PLUGINS = ("tls", "sqldrivers", "networkinformation", "imageformats")


def terminal_qt_directories(prefix: Path) -> list[Path]:
    cache = cmake_cache_value(prefix, ("Qt6_DIR", "QT6_INSTALL_PREFIX", "Qt6Core_DIR"))
    result: list[Path] = []
    for key in ("Qt6Core_DIR", "Qt6_DIR"):
        if cache.get(key):
            qt = Path(cache[key])
            # <qt>/lib/cmake/Qt6 or <qt>/cmake...; also support merged prefixes.
            result.append(qt.parents[2] if len(qt.parents) >= 3 else qt)
    if cache.get("QT6_INSTALL_PREFIX"):
        result.append(Path(cache["QT6_INSTALL_PREFIX"]))
    return list(dict.fromkeys(result))


def collect_terminal_runtime(prefix: Path, tui_prefix: Path, payload: Path, platform_id: str,
                             search: list[Path], runtime: list[Path],
                             msvc_runtime_dirs: list[Path] | None) -> list[Path]:
    windows = platform_id.startswith("windows-")
    suffix = ".exe" if windows else ""
    dest = payload / "bin"
    source = bin_dir(tui_prefix)
    machine = WINDOWS_PE_MACHINES.get(platform_id)
    qt_roots = terminal_qt_directories(tui_prefix)
    if prefix != tui_prefix:
        qt_roots.extend(terminal_qt_directories(prefix))
    extra = [source, tui_prefix, tui_prefix / "lib", tui_prefix / "lib64"]
    for app in ("NeverD Harness.app", "NeverD.app"):
        frameworks = tui_prefix / app / "Contents/Frameworks"
        if frameworks.is_dir():
            extra.append(frameworks)
    for qt in qt_roots:
        extra.extend((qt / "bin", qt / "lib"))
    terminal_search = list(dict.fromkeys([*search, *extra]))

    roots = [source / (name + suffix) for name in
             ("neverd-harness-tui", "neverd-harness", "neverd-harness-python")]
    options = dict(allow_qt=True)
    if windows:
        options.update(msvc_runtime_dirs=msvc_runtime_dirs, windows_machine=machine, discover_msvc=True)

    def collect(images: list[Path]) -> list[Path]:
        return collect_runtime(images, list(terminal_search), **options)

    libraries = collect(roots)

    # Build trees use the Qt kit's plugins; installed desktop packages and
    # previously packaged CLI archives carry their own.
    plugin_roots = [
        tui_prefix / "bin/qt-plugins",
        tui_prefix / "plugins",
        tui_prefix / "bin",
        tui_prefix / "NeverD Harness.app/Contents/PlugIns",
        tui_prefix / "NeverD.app/Contents/PlugIns",
    ]
    for library in libraries:
        framework = qt_framework(library)
        if framework is not None:
            parent = framework.parent
            plugin_roots.extend((parent.parent / "PlugIns", parent.parent / "plugins"))
        else:
            parent = library.parent
            plugin_roots.extend((parent.parent / "plugins", parent.parent / "share/qt/plugins",
                                 parent.parent / "share/qt6/plugins"))
    for qt in qt_roots:
        plugin_roots.extend((qt / "plugins", qt / "share/qt/plugins", qt / "share/qt6/plugins"))

    plugins: list[Path] = []
    for category in QT_TERMINAL_PLUGINS:
        selected = next((root / category for root in plugin_roots
                         if (root / category).is_dir() and any((root / category).iterdir())), None)
        if selected is None:
            continue
        for plugin in sorted(selected.iterdir()):
            if not plugin.is_file():
                continue
            name = plugin.name.lower()
            if not (name.endswith((".so", ".dylib", ".dll"))):
                continue
            if category == "sqldrivers" and "qsqlite" not in name:
                continue
            if machine is not None:
                actual = pe_machine(plugin)
                if actual is not None and actual != machine:
                    continue
            target = dest / "qt-plugins" / category / plugin.name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(plugin, target)
            plugins.append(plugin)

    if plugins:
        libraries.extend(collect(plugins))

    # Qt's OpenSSL TLS backend loads these libraries dynamically.
    if any("qopensslbackend" in plugin.name.lower() for plugin in plugins):
        openssl_dirs = list(dict.fromkeys([
            *terminal_search, *[library.parent for library in libraries]]))
        for pattern in (("libssl-*.dll", "libcrypto-*.dll") if windows else
                        ("libssl*.dylib", "libcrypto*.dylib") if platform_id.startswith("macos-") else
                        ("libssl.so.3", "libcrypto.so.3")):
            found_ssl = None
            for directory in openssl_dirs:
                if not directory.is_dir():
                    continue
                matches = sorted(path for path in directory.glob(pattern) if path.is_file())
                if machine is not None:
                    matches = [path for path in matches if pe_machine(path) == machine]
                if matches:
                    # Prefer versioned names when both development links and
                    # runtime names are present.
                    found_ssl = matches[-1]
                    break
            if found_ssl is not None:
                libraries.append(found_ssl)
                libraries.extend(collect([found_ssl]))

    bundled = {path.name.lower() if windows else path.name for path in dest.iterdir()}
    result = list(runtime)
    for library in libraries:
        framework = qt_framework(library) if platform_id.startswith("macos-") else None
        if framework is not None:
            target_framework = dest / framework.name
            if not target_framework.exists():
                shutil.copytree(framework, target_framework, symlinks=True,
                                ignore=shutil.ignore_patterns("Headers", "*.prl", "_CodeSignature"))
            if framework.name not in bundled:
                bundled.add(framework.name)
            continue
        name = library.name.lower() if windows else library.name
        if name not in bundled:
            if python_framework_for(library):
                if library not in result:
                    result.append(library)
                continue
            shutil.copy2(library, dest / library.name)
            bundled.add(name)
        if library not in result:
            existing = dest / library.name
            # Pruning keeps libraries by name; retain the collected entries for it.
            result.append(existing if existing.exists() else library)

    (dest / "qt.conf").write_text(
        "[Paths]" + chr(10) + "Prefix = ." + chr(10) + "Libraries = ." + chr(10)
        + "Plugins = qt-plugins" + chr(10), encoding="utf-8")

    repo = Path(__file__).resolve().parents[1]
    for relative in ("share/neverd-harness/licenses",
                     "share/neverd/licenses/FTXUI", "share/neverd/licenses/QT",
                     "share/neverd/licenses/json-schema-validator",
                     "share/neverd/licenses/tomlplusplus",
                     "share/neverd/licenses/monocypher",
                     "share/neverd/licenses/icu"):
        notice = tui_prefix / relative
        if notice.is_dir():
            shutil.copytree(notice, payload / relative, symlinks=True, dirs_exist_ok=True)
    fallback = {
        "share/neverd-harness/licenses/monty/Monty-LICENSE.txt":
            repo / "tools/neverd-harness/runtime/Monty-LICENSE.txt",
        "share/neverd/licenses/FTXUI/LICENSE": repo / "third_party/FTXUI/LICENSE",
    }
    for relative, notice in fallback.items():
        target = payload / relative
        if not target.exists() and notice.is_file():
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(notice, target)
    monty = tui_prefix / "tools/neverd-harness/harness-python/monty.cdx.json"
    target = payload / "share/neverd-harness/licenses/monty/monty.cdx.json"
    if monty.is_file() and not target.exists():
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(monty, target)
    return result


def terminal_nested(binary: Path, payload_bin: Path) -> bool:
    try:
        relative = binary.relative_to(payload_bin)
    except ValueError:
        return False
    if len(relative.parts) < 2:
        return False
    top = relative.parts[0]
    return top == "qt-plugins" or (top.startswith("Qt") and top.endswith(".framework"))


def stage_payload(prefix: Path, payload: Path, platform_id: str,
                  msvc_runtime_dirs: list[Path] | None = None,
                  tui_source: Path | None = None) -> None:
    source_bin = bin_dir(prefix)
    dest_bin = payload / "bin"
    dest_bin.mkdir(parents=True)
    search = [source_bin, prefix, prefix / "lib", prefix / "lib64"]
    if (prefix / "NeverD.app" / "Contents" / "Frameworks").is_dir():
        search.append(prefix / "NeverD.app" / "Contents" / "Frameworks")
        search.append(prefix / "NeverD.app" / "Contents" / "MacOS")

    for entry in sorted(source_bin.iterdir()):
        if (entry.name in HARNESS_NAMES or entry.name in {"signature", "plugins", "qt-plugins",
                                                          "qt.conf", "ndh-tui", "ndh-tui.cmd"}
                or entry.name.startswith("neverd-harness-tui")
                or entry.name.startswith("neverd-harness-python")
                or is_gui_name(entry.name) or is_qt_name(entry.name)):
            continue
        if entry.is_dir():
            if entry.name == "licenses":
                shutil.copytree(entry, dest_bin / entry.name, symlinks=True)
            continue
        if is_cli_executable(entry) or entry.suffix.lower() in {".dylib", ".so", ".dll"}:
            target = dest_bin / entry.name
            if entry.is_symlink():
                target.symlink_to(os.readlink(entry))
            else:
                shutil.copy2(entry, target)

    windows_machine = WINDOWS_PE_MACHINES.get(platform_id)
    if windows_machine is not None:
        main_binary = dest_bin / "neverd.exe"
        main_machine = pe_machine(main_binary)
        if main_machine is not None and main_machine != windows_machine:
            raise SystemExit(
                f"{main_binary.name} has PE machine 0x{main_machine:04x}, "
                f"expected 0x{windows_machine:04x} for {platform_id}")
        for path in list(dest_bin.iterdir()):
            if path.is_file() and is_msvc_runtime_library(path.name):
                if pe_machine(path) != windows_machine:
                    path.unlink()

    # A desktop install contains more than the linked CPython DLL/shared
    # object. Keep the matching stdlib and audit its native extensions too.
    license = Path("share/neverd/licenses/CPython/LICENSE.txt")
    extensions = []
    if (prefix / license).is_file():
        (payload / license.parent).mkdir(parents=True, exist_ok=True)
        shutil.copy2(prefix / license, payload / license)
        if windows_machine is not None:
            for config in source_bin.glob("python3*._pth"):
                if not config.with_suffix(".dll").is_file():
                    continue
                for entry in (config, config.with_suffix(".zip"), *source_bin.glob("*.pyd")):
                    shutil.copy2(entry, dest_bin)
        elif platform_id.startswith("linux-"):
            for folder in ("lib", "lib64"):
                home = prefix / folder / "python"
                if (home / "lib").is_dir():
                    shutil.copytree(home, dest_bin / "python")
                    extensions = list(dest_bin.glob("python/lib/python3.*/lib-dynload/*.so"))
                    break

    if windows_machine is not None:
        # The embedded CPython DLL and its extension modules are copied from
        # the build directory, which can hold the host x64 pythonXY.dll after
        # an ARM64 cross build. Refuse a runtime the target cannot load.
        for path in sorted(dest_bin.iterdir()):
            if not path.is_file() or path.is_symlink():
                continue
            if not (is_python_runtime_library(path.name) or path.suffix.lower() == ".pyd"):
                continue
            python_machine = pe_machine(path)
            if python_machine is not None and python_machine != windows_machine:
                raise SystemExit(
                    f"{path.name} has PE machine 0x{python_machine:04x}, "
                    f"expected 0x{windows_machine:04x} for {platform_id}")
    terminal_prefix = find_prefix(tui_source) if tui_source is not None else prefix
    terminal = stage_terminal(terminal_prefix, payload, platform_id)
    if tui_source is not None and terminal is None:
        raise FileNotFoundError(f"no neverd-harness-tui under {tui_source}")
    terminal_names = {name + suffix for name in
                      ("neverd-harness-tui", "neverd-harness", "neverd-harness-python")
                      for suffix in ("", ".exe")}
    staged = [path for path in dest_bin.iterdir() if path.is_file() and not path.is_symlink()
              and path.name not in terminal_names]
    staged.extend(extensions)
    if windows_machine is not None:
        runtime = collect_runtime(staged, search, msvc_runtime_dirs=msvc_runtime_dirs,
                                  windows_machine=windows_machine, discover_msvc=True)
    elif platform_id.startswith("macos-"):
        # Resolve @loader_path against the source layout, before the desktop
        # frameworks have been relocated into the CLI payload.
        runtime = collect_runtime([source_bin / path.name for path in staged], search)
    else:
        runtime = collect_runtime(staged, search)
    bundled_names = {path.name.lower() if windows_machine is not None else path.name
                     for path in dest_bin.iterdir()}
    for library in runtime:
        name = library.name.lower() if windows_machine is not None else library.name
        if library.parent == dest_bin or name in bundled_names:
            continue
        if is_qt_name(library.name) or python_framework_for(library):
            continue
        shutil.copy2(library, dest_bin / library.name)
        bundled_names.add(name)

    if terminal is not None:
        collected = collect_terminal_runtime(prefix, terminal, payload, platform_id, search,
                                             runtime, msvc_runtime_dirs)
        runtime.extend(path for path in collected
                       if path not in runtime and python_framework_for(path))

    if platform_id.startswith("linux-"):
        prune_search = list(search)
        if terminal is not None:
            prune_search.extend([bin_dir(terminal), terminal / "lib", terminal / "lib64"])
            for qt in terminal_qt_directories(terminal):
                prune_search.append(qt / "lib")
        prune_unreachable_linux_libraries(dest_bin, prune_search)

    python_libs = [path for path in runtime if any(
        marker.lower() in str(path).lower() for marker in PYTHON_MARKERS)]
    if python_libs:
        copy_python_runtime(dest_bin, python_libs)
        if platform_id == "macos-arm64":
            thin_macos_python_runtime(dest_bin / "Python.framework", "arm64")
    if python_libs or (source_bin / "sdk").is_dir() or (prefix / license).is_file():
        copy_python_support(prefix, payload)

    licenses = prefix / "bin" / "licenses"
    if licenses.is_dir() and not (dest_bin / "licenses").exists():
        shutil.copytree(licenses, dest_bin / "licenses", symlinks=True)

    repo = Path(__file__).resolve().parents[1]
    for name in ("LICENSE", "README.md", "NOTICE"):
        source = prefix / name
        if not source.is_file():
            source = repo / name
        if source.is_file():
            shutil.copy2(source, payload / name)

    macho_files = [path for path in dest_bin.rglob("*")
                   if path.is_file() and not path.is_symlink()]
    for path in macho_files:
        if platform_id.startswith("macos-"):
            rewrite_macos(path, dest_bin)
        elif platform_id.startswith("linux-") and path.parent == dest_bin:
            # The nested CPython extensions keep the same relative rpath
            # back to the engine directory as in the audited desktop tree.
            rewrite_linux(path)
        elif (platform_id.startswith("linux-") and terminal_nested(path, dest_bin)
              and is_elf(path) and shutil.which("patchelf")):
            subprocess.run(["patchelf", "--set-rpath", "$ORIGIN/../../", str(path)],
                           check=True, capture_output=True)
        if path.suffix == "" or path.suffix.lower() == ".exe":
            path.chmod(path.stat().st_mode | stat.S_IEXEC)
    if platform_id.startswith("macos-"):
        for path in macho_files:
            sign_macos(path)

    # Keep the entrypoint and its references from one complete skill bundle.
    # Never mix a legacy staged entrypoint with a newer tree's references.
    relative_skill = Path("skills/neverd-cli")
    canonical = repo / "resources" / relative_skill
    documents = sorted(path.relative_to(canonical) for path in canonical.rglob("*.md")
                       if path.is_file())
    if Path("SKILL.md") not in documents:
        raise FileNotFoundError(f"missing CLI skill in {canonical}")
    skill = source_bin / relative_skill
    if not all((skill / path).is_file() for path in documents):
        skill = canonical
    for path in documents:
        destination = dest_bin / relative_skill / path
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(skill / path, destination)


def write_archive(payload: Path, archive: Path, platform_id: str) -> None:
    archive.parent.mkdir(parents=True, exist_ok=True)
    if platform_id.startswith("windows-"):
        # Older Windows updaters can swap the staging directory itself, but
        # lose the source path when renaming a nested package directory.
        with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as zipped:
            for path in payload.rglob("*"):
                zipped.write(path, path.relative_to(payload).as_posix())
        return
    with tarfile.open(archive, "w:xz") as tar:
        tar.add(payload, arcname=payload.name)


def package_cli(*, source: Path, release_id: str, output: Path,
                platform_id: str | None = None, verify: bool = True,
                msvc_runtime_dirs: list[Path] | None = None,
                tui_source: Path | None = None,
                require_tui: bool = False) -> Path:
    platform_id = platform_id or host_platform()
    prefix = find_prefix(source)
    root_name = payload_root_name(release_id, platform_id)
    with tempfile.TemporaryDirectory(prefix="neverd-cli-package-") as directory:
        payload = Path(directory) / root_name
        payload.mkdir()
        extra = {"tui_source": tui_source} if tui_source is not None else {}
        if msvc_runtime_dirs:
            stage_payload(prefix, payload, platform_id, msvc_runtime_dirs, **extra)
        else:
            stage_payload(prefix, payload, platform_id, **extra)
        if require_tui:
            suffix = ".exe" if platform_id.startswith("windows-") else ""
            if not (payload / "bin" / ("neverd-harness-tui" + suffix)).is_file():
                raise FileNotFoundError(
                    "CLI package requires neverd-harness-tui; build it or pass --tui-source")
        if verify:
            verify_standalone(payload, platform_id)
        archive = output / archive_name(release_id, platform_id) if output.is_dir() or not output.suffix else output
        if archive.is_dir():
            archive = archive / archive_name(release_id, platform_id)
        write_archive(payload, archive, platform_id)
    digest = sha256_file(archive)
    sums = archive.parent / "SHA256SUMS"
    previous = sums.read_text() if sums.exists() else ""
    kept = [row for row in previous.splitlines() if row and not row.endswith("  " + archive.name)]
    sums.write_text("".join(row + "\n" for row in kept) + f"{digest}  {archive.name}\n")
    print(archive)
    print(digest)
    return archive


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True,
                        help="Build directory, install prefix, or staged desktop package")
    parser.add_argument("--release-id", required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--platform", dest="platform_id",
                        choices=("linux-x86_64", "linux-arm64", "macos-arm64",
                                 "windows-x64", "windows-arm64"))
    parser.add_argument("--msvc-runtime-dir", type=Path, action="append", default=[],
                        help="Directory containing target-architecture MSVC runtime DLLs (repeatable)")
    parser.add_argument("--tui-source", type=Path,
                        help="Separate build directory or installed prefix supplying the Harness terminal workspace")
    parser.add_argument("--require-tui", action="store_true",
                        help="Fail if the package would not contain neverd-harness-tui")
    parser.add_argument("--no-verify", action="store_true")
    args = parser.parse_args(argv)
    try:
        package_cli(source=args.source, release_id=args.release_id, output=args.output,
                    platform_id=args.platform_id, verify=not args.no_verify,
                    msvc_runtime_dirs=args.msvc_runtime_dir,
                    tui_source=args.tui_source, require_tui=args.require_tui)
    except (OSError, SystemExit, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
