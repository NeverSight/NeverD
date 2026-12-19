"""Check that a staged desktop product contains no paths into its build machine."""

import mmap
import os
from pathlib import Path
import re
import sys


def check_release_paths(product: Path, roots, entries=None) -> None:
    roots = set(map(Path, roots))
    home = Path.home()
    if home.parent.name.lower() in ("users", "home"):
        roots.add(home)
    prefixes = set()
    for root in roots:
        for path in (root.absolute(), root.resolve()):
            if path == Path(path.anchor):
                continue
            posix = path.as_posix().rstrip("/") + "/"
            for spelling in (posix, posix.replace("/", "\\"), posix.replace("/", "\\\\")):
                prefixes.update(spelling.encode(codec) for codec in ("utf-8", "utf-16le", "utf-16be"))
    if not prefixes:
        return
    pattern = re.compile(b"|".join(map(re.escape, sorted(prefixes))), re.IGNORECASE if os.name == "nt" else 0)
    files = (entry for item in (entries or [product])
             for entry in (item.rglob("*") if item.is_dir() and not item.is_symlink() else [item]))
    for entry in files:
        if entry.is_symlink():
            if pattern.search(os.fsencode(os.readlink(entry))):
                raise RuntimeError(f"Build-machine path in {entry.relative_to(product)}")
            continue
        if not entry.is_file() or not entry.stat().st_size:
            continue
        with entry.open("rb") as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
            if pattern.search(data):
                raise RuntimeError(f"Build-machine path in {entry.relative_to(product)}")


if __name__ == "__main__":
    check_release_paths(Path(sys.argv[1]), sys.argv[1:])
