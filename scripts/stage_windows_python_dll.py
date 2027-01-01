#!/usr/bin/env python3
"""Stage a Windows CPython runtime DLL whose PE machine matches the target.

When a Windows ARM64 engine is cross-compiled, or configured against an x64
interpreter, the Python found by CMake can be the host x64 runtime. Copying
that DLL next to the engine produces a package that cannot load its embedded
Python. This helper copies the requested DLL only when its PE machine matches
the target, and otherwise looks for a same-named DLL of the right architecture
in the supplied runtime directories, such as the extracted ARM64 embeddable
package.
"""

import argparse
from pathlib import Path
import shutil
import struct
import sys

PE_MACHINES = {"x64": 0x8664, "amd64": 0x8664, "x86_64": 0x8664,
               "arm64": 0xAA64, "aarch64": 0xAA64}


def pe_machine(path: Path) -> int | None:
    """Return the COFF Machine field, or None for a missing or non-PE file."""
    try:
        with Path(path).open("rb") as stream:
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


def target_machine(target: str) -> int:
    machine = PE_MACHINES.get(target.lower())
    if machine is None:
        raise SystemExit(f"unsupported Windows target architecture {target!r}")
    return machine


def select_python_dll(source: Path, target: str, search_dirs: list[Path]) -> Path:
    """Return a python DLL matching the target, preferring the configured one."""
    machine = target_machine(target)
    if source.is_file() and pe_machine(source) == machine:
        return source
    for directory in search_dirs:
        candidate = Path(directory) / source.name
        if candidate.is_file() and pe_machine(candidate) == machine:
            return candidate
    found = pe_machine(source) if source.is_file() else None
    described = f"PE machine 0x{found:04x}" if found is not None else "not a PE file"
    searched = ", ".join(str(Path(d)) for d in search_dirs) or "no runtime directories"
    raise SystemExit(
        f"{source} is {described}, expected 0x{machine:04x} for Windows {target}; "
        f"no matching {source.name} in {searched}. Point "
        "NEVERD_DESKTOP_PYTHON_RUNTIME or NEVERD_WINDOWS_PYTHON_RUNTIME_DIRS at "
        "the embeddable CPython package for the target architecture.")


def verify_runtime_dir(directory: Path, target: str) -> None:
    """Fail when a staged Windows Python runtime contains another architecture."""
    machine = target_machine(target)
    checked = 0
    for path in sorted(Path(directory).iterdir()):
        if not path.is_file() or path.suffix.lower() not in {".dll", ".pyd"}:
            continue
        if path.name.lower().startswith("vcruntime"):
            continue
        found = pe_machine(path)
        if found is None:
            continue
        checked += 1
        if found != machine:
            raise SystemExit(
                f"{path} has PE machine 0x{found:04x}, expected 0x{machine:04x} "
                f"for Windows {target}")
    if not checked:
        raise SystemExit(f"{directory} contains no Python runtime binaries")


def main(argv: list[str] | None = None) -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--target", required=True, help="x64 or ARM64")
    parser.add_argument("--source", type=Path, help="Python DLL found by CMake")
    parser.add_argument("--destination", type=Path, help="directory that receives the DLL")
    parser.add_argument("--search-dir", type=Path, action="append", default=[])
    parser.add_argument("--verify-dir", type=Path,
                        help="check every DLL and PYD in this runtime directory")
    args = parser.parse_args(argv)
    if args.verify_dir is not None:
        verify_runtime_dir(args.verify_dir, args.target)
        return
    if args.source is None or args.destination is None:
        parser.error("--source and --destination are required unless --verify-dir is given")
    selected = select_python_dll(args.source, args.target, args.search_dir)
    args.destination.mkdir(parents=True, exist_ok=True)
    destination = args.destination / args.source.name
    if selected.resolve() != destination.resolve():
        shutil.copy2(selected, destination)
    if selected != args.source:
        print(f"Staged {selected} instead of {args.source} for Windows {args.target}")


if __name__ == "__main__":
    sys.exit(main())
