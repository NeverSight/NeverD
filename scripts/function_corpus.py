"""File contracts shared by the three offline function corpus stages."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import shutil
import subprocess

if __package__:
    from .benchmark_binary_diff import digest, load, require, save
else:
    from benchmark_binary_diff import digest, load, require, save


def identity(*parts) -> str:
    data = json.dumps(parts, sort_keys=True, separators=(",", ":")).encode()
    return hashlib.sha256(data).hexdigest()


def iter_rows(path: Path):
    with path.open(encoding="utf-8") as stream:
        for line in stream:
            yield json.loads(line)


def read_rows(path: Path) -> list[dict]:
    return list(iter_rows(path))


def write_rows(path: Path, rows) -> None:
    with path.open("x", encoding="utf-8", newline="\n") as out:
        for row in rows:
            out.write(json.dumps(row, sort_keys=True, separators=(",", ":"), allow_nan=False) + "\n")


def _inventory(root):
    files = {}
    for path in sorted(root.rglob("*")):
        require(not path.is_symlink(), f"symlink in corpus: {path}")
        if not path.is_dir() and path != root / "manifest.json":
            require(path.is_file(), f"not a regular file: {path}")
            files[path.relative_to(root).as_posix()] = digest(path)
    return files


def seal(root: Path, stage: str, **metadata) -> None:
    """Write last. A directory missing this receipt is never a completed stage."""
    save(root / "manifest.json", dict(schema=f"neverd.function.{stage}.v1",
                                      files=_inventory(root), **metadata))


def verify_stage(root: Path, stage: str) -> dict:
    manifest = load(root / "manifest.json")
    require(manifest.get("schema") == f"neverd.function.{stage}.v1", f"expected {stage} manifest")
    require(manifest.get("files") == _inventory(root), f"{stage} inventory or SHA-256 mismatch")
    return manifest


def resolve_tools(**names):
    paths = {}
    for tool, name in names.items():
        path = shutil.which(name)
        require(path is not None, f"missing {tool}: {name}")
        # Keep the basename (ld.lld and llvm-strip may be multi-call programs).
        paths[tool] = str(Path(path).absolute())
    return paths


def tool_versions(paths):
    return {key: {"sha256": digest(Path(path)),
                  "version": subprocess.check_output([path, "--version"], text=True).splitlines()[0]}
            for key, path in paths.items()}
