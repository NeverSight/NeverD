#!/usr/bin/env python3
"""Write neverd-<version>-signatures.tar.xz from the runtime signature trees."""

from __future__ import annotations

import argparse
import tarfile
from pathlib import Path

if __package__:
    from .release_digest import sha256_file
else:
    from release_digest import sha256_file


RUNTIME_ENTRIES = ("elf", "macho", "pe", "features", "linux-kernel", "README.md")


def add_tree(archive: tarfile.TarFile, source: Path, arcname: str) -> None:
    archive.add(source, arcname=arcname, recursive=True,
                filter=lambda info: None if "/.git" in f"/{info.name}" or
                info.name.endswith("__pycache__") or "/__pycache__/" in f"/{info.name}/"
                else info)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=Path(__file__).resolve().parents[1] / "signatures")
    parser.add_argument("--version", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    missing = [name for name in RUNTIME_ENTRIES if not (args.source / name).exists()]
    if missing:
        raise SystemExit("missing signature entries: " + ", ".join(missing))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    archive_name = f"neverd-{args.version}-signatures.tar.xz"
    archive_path = args.output / archive_name if args.output.is_dir() or not args.output.suffix else args.output
    if archive_path.is_dir():
        archive_path = archive_path / archive_name
    with tarfile.open(archive_path, "w:xz") as archive:
        for name in RUNTIME_ENTRIES:
            add_tree(archive, args.source / name, f"signature/{name}")
    digest = sha256_file(archive_path)
    sums = archive_path.parent / "SHA256SUMS"
    line = f"{digest}  {archive_path.name}\n"
    previous = sums.read_text() if sums.exists() else ""
    kept = [row for row in previous.splitlines() if row and not row.endswith("  " + archive_path.name)]
    sums.write_text("".join(row + "\n" for row in kept) + line)
    print(archive_path)
    print(digest)


if __name__ == "__main__":
    main()
