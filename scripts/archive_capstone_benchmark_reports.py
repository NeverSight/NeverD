#!/usr/bin/env python3
"""Archive report directories from reviewed Capstone benchmarks and verify every file before removal.

Run from any directory with a benchmark round path and one or more report names.
The recovery index next to each .tar.zst records how to restore it from the round.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import subprocess
import sys
import tarfile
import tempfile


def digest(stream):
    sha = hashlib.sha256()
    for chunk in iter(lambda: stream.read(1024 * 1024), b""):
        sha.update(chunk)
    return sha.hexdigest()


def file_digest(path):
    with path.open("rb") as stream:
        return digest(stream)


def report_files(source):
    files = []
    for path in [source, *source.rglob("*")]:
        if path.is_symlink() or not (path.is_file() or path.is_dir()):
            raise ValueError(f"unexpected report entry {path}")
        if path.is_file():
            files.append(path)
    return files


def pack(source, target):
    with target.open("wb") as compressed, subprocess.Popen(
        ["zstd", "-q", "-c"], stdin=subprocess.PIPE, stdout=compressed
    ) as process:
        with tarfile.open(fileobj=process.stdin, mode="w|", dereference=True) as archive:
            archive.add(source, arcname=source.name)
        process.stdin.close()
        if process.wait():
            raise ValueError(f"could not compress {source}")


def verify(archive, category):
    members = {}
    with subprocess.Popen(["zstd", "-qdc", archive], stdout=subprocess.PIPE) as process:
        with tarfile.open(fileobj=process.stdout, mode="r|") as reader:
            for entry in reader:
                path = PurePosixPath(entry.name)
                if path.parts[:1] != (category,) or ".." in path.parts:
                    raise ValueError(f"unexpected archive path {entry.name}")
                if entry.isdir():
                    continue
                if not entry.isfile() or entry.name in members:
                    raise ValueError(f"unexpected archive entry {entry.name}")
                with reader.extractfile(entry) as stream:
                    members[entry.name] = [entry.size, digest(stream)]
        # Consume any tar padding and check zstd's frame checksum and exit status.
        while process.stdout.read(1024 * 1024):
            pass
        if process.wait():
            raise ValueError(f"could not decompress {archive}")
    if not members:
        raise ValueError(f"no report files in {archive}")
    return members


def check_reports(directory, source, recorded, *, require_all):
    files = report_files(source)
    if require_all and len(files) != len(recorded):
        raise ValueError(f"report contents changed while archiving {source}")
    for path in files:
        name = path.relative_to(directory).as_posix()
        if recorded.get(name) != [path.stat().st_size, file_digest(path)]:
            raise ValueError(f"report differs from the verified archive: {path}")
    return files


def install_once(temporary, published):
    try:
        os.link(temporary, published)
    except FileExistsError:
        pass


def reviewed_run(directory, review_name, run_name, conclusions):
    review_path = directory / review_name
    run_path = directory / run_name
    if not review_path.is_file() or not run_path.is_file():
        return False
    review = json.loads(review_path.read_text())
    run = json.loads(run_path.read_text())
    return (
        review.get("complete") is True
        and review.get("run") == run
        and run.get("status") == "completed"
        and run.get("conclusion") in conclusions
    )


def archive_reports(directory, category):
    directory = directory.resolve()
    if category not in {"native", "profile", "profiles", "evidence", "grid", "product", "compiler", "public"}:
        raise ValueError(f"unknown report directory {category}")
    decision = directory / "decision.json"
    if category == "profile":
        # Historical profiles ran separately from the round's main benchmark.
        finished = reviewed_run(directory, "profile-review.json", "profile-run.json", {"success"})
    elif decision.is_file():
        finished = json.loads(decision.read_text())["complete"] is True
    else:
        finished = reviewed_run(
            directory, "failure-assessment.json", "native-run.json", {"failure", "cancelled", "timed_out"}
        )
    if not finished:
        raise ValueError(f"benchmark has not finished in {directory}")
    source = directory / category
    storage = directory / "archive"
    archive = storage / f"{category}.tar.zst"
    index = storage / f"{category}-index.json"
    if any(path.is_symlink() for path in (source, storage, archive, index)):
        raise ValueError(f"unexpected symlink in the report or archive path for {source}")
    if source.exists() and not source.is_dir():
        raise ValueError(f"expected a report directory at {source}")
    storage.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=storage) as temporary:
        work = Path(temporary)
        if not archive.exists():
            if index.exists() or not source.is_dir() or not report_files(source):
                raise ValueError(f"missing archive or report files for {source}")
            candidate = work / archive.name
            pack(source, candidate)
            # Publish only a complete, readable archive. Another invocation may have won.
            recorded = verify(candidate, category)
            check_reports(directory, source, recorded, require_all=True)
            install_once(candidate, archive)
            if not candidate.samefile(archive):
                recorded = verify(archive, category)
        else:
            recorded = verify(archive, category)
        receipt = {
            "archive": archive.name,
            "archive_sha256": file_digest(archive),
            "archive_bytes": archive.stat().st_size,
            "original_bytes": sum(size for size, _ in recorded.values()),
            "members": recorded,
            "restore": f"From the round directory: zstd -dc archive/{archive.name} | tar -xf -",
            "sha256_verified_after_decompression": True,
        }
        temp_index = work / index.name
        temp_index.write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
        install_once(temp_index, index)
        stored = json.loads(index.read_text())
        if any(stored.get(k) != receipt[k] for k in ("archive", "archive_sha256", "members")):
            raise ValueError(f"existing recovery index differs from {archive}")
    if source.is_dir():
        files = check_reports(directory, source, recorded, require_all=False)
        # On retry, finish removing just the archived files still present.
        for path in files:
            path.unlink(missing_ok=True)
        directories = sorted((p for p in source.rglob("*") if p.is_dir()), reverse=True)
        for path in [*directories, source]:
            if path.exists():
                path.rmdir()
    return receipt


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="benchmark round with a decision or a completed failure assessment")
    parser.add_argument("categories", nargs="+", help="report directories, for example native or profiles")
    args = parser.parse_args()
    try:
        for category in args.categories:
            receipt = archive_reports(args.directory, category)
            print(f"{category}: {receipt['original_bytes']} bytes in {receipt['archive_bytes']} archived bytes")
    except (OSError, KeyError, ValueError, tarfile.TarError) as exc:
        print(exc, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
