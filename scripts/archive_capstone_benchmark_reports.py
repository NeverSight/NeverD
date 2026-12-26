#!/usr/bin/env python3
"""Archive report directories from reviewed Capstone benchmarks and verify every file before removal.

Run from any directory with a benchmark round path and one or more report names.
The recovery index next to each .tar.zst records how to restore it from the round.
"""

import argparse
import hashlib
from itertools import chain
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import stat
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
    for path in chain((source,), source.rglob("*")):
        if path.is_symlink():
            raise ValueError(f"unexpected report entry {path}")
        if path.is_file():
            files.append(path)
        elif not path.is_dir():
            raise ValueError(f"unexpected report entry {path}")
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


def read_json_object(path):
    value = json.loads(path.read_bytes())
    if not isinstance(value, dict):
        raise ValueError(f"{path.name}: expected a JSON object")
    return value


def reviewed_run(directory, review_name, run_name, conclusions):
    review_path = directory / review_name
    run_path = directory / run_name
    if not review_path.is_file() or not run_path.is_file():
        return False
    review = read_json_object(review_path)
    run = read_json_object(run_path)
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
    else:
        has_decision = decision.is_file()
        data = read_json_object(decision) if has_decision else {}
        finished = data.get("complete") is True
        if category == "native" and "complete" not in data:
            # Early rounds recorded native completion separately from publication.
            finished = reviewed_run(directory, "native-review.json", "native-run.json", {"success"})
        if not has_decision and not finished:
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
        stored = read_json_object(index)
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


def share_identical_reviews(directory):
    """Keep separate writable files but share storage for equal completed JSON reviews."""
    directory = directory.resolve()
    decision = directory / "decision.json"
    if decision.is_symlink() or not decision.is_file() or read_json_object(decision).get("complete") is not True:
        raise ValueError(f"missing completed review in {directory}")
    if sys.platform == "darwin":
        # clonefile fails on filesystems without clone support.
        import ctypes
        libc = ctypes.CDLL(None, use_errno=True)
        clone = libc.clonefile
        clone.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint32]
        clone.restype = ctypes.c_int
        def copy(source, target):
            if clone(os.fsencode(source), os.fsencode(target), 0) != 0:
                err = ctypes.get_errno()
                raise OSError(err, os.strerror(err), target)
    elif sys.platform.startswith("linux"):
        def copy(source, target):
            subprocess.run(["cp", "--reflink=always", "--", source, target], check=True)
    else:
        raise ValueError(f"filesystem cloning is unavailable on {sys.platform}")

    reference = decision.stat()
    sha = file_digest(decision)
    storage = directory / "archive"
    index = storage / "shared-reviews.json"
    if storage.is_symlink() or index.is_symlink():
        raise ValueError(f"unexpected symlink in the review index path {index}")
    identity = [sha, reference.st_dev, reference.st_ino, reference.st_size, reference.st_mtime_ns]
    receipt = read_json_object(index) if index.is_file() else {}
    shared = receipt.get("files", {}) if receipt.get("source") == identity else {}
    results = {}
    with tempfile.TemporaryDirectory(dir=directory) as work:
        temporary = Path(work) / "review"
        for path in sorted(directory.glob("*.json")):
            before = path.lstat()
            if (not stat.S_ISREG(before.st_mode) or before.st_nlink != 1
                    or before.st_ino == reference.st_ino or before.st_size != reference.st_size):
                continue
            if shared.get(path.name) == [before.st_ino, before.st_ctime_ns]:
                continue
            if (before.st_uid, before.st_gid) != (reference.st_uid, reference.st_gid) or file_digest(path) != sha:
                continue
            copy(decision, temporary)
            shutil.copystat(path, temporary)
            if file_digest(temporary) != sha or file_digest(path) != sha:
                raise ValueError(f"review changed while cloning {path}")
            now = path.lstat()
            if (before.st_ino, before.st_ctime_ns) != (now.st_ino, now.st_ctime_ns):
                raise ValueError(f"review changed while cloning {path}")
            temporary.replace(path)
            installed = path.stat()
            shared[path.name] = [installed.st_ino, installed.st_ctime_ns]
            results[path.name] = before.st_size
        if results:
            storage.mkdir(exist_ok=True)
            temporary.write_text(json.dumps({"source": identity, "files": shared}, indent=2) + "\n")
            temporary.replace(index)
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="benchmark round with a decision or a completed failure assessment")
    parser.add_argument("--share-identical-reviews", action="store_true", help="clone byte-identical completed JSON summaries on a copy-on-write filesystem")
    parser.add_argument("categories", nargs="*", help="report directories, for example native or profiles")
    args = parser.parse_args()
    if not args.categories and not args.share_identical_reviews:
        parser.error("provide report categories or --share-identical-reviews")
    try:
        for category in args.categories:
            receipt = archive_reports(args.directory, category)
            print(f"{category}: {receipt['original_bytes']} bytes in {receipt['archive_bytes']} archived bytes")
        if args.share_identical_reviews:
            shared = share_identical_reviews(args.directory)
            print(f"Shared {sum(shared.values())} bytes across {len(shared)} independent review files")
    except (OSError, KeyError, ValueError, subprocess.CalledProcessError, tarfile.TarError) as exc:
        print(exc, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
