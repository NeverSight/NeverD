#!/usr/bin/env python3
"""Optionally populate the reviewed public source cache; no repositories or build hooks."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import subprocess

if __package__:
    from .make_open_function_samples import CATALOG, digest
else:
    from make_open_function_samples import CATALOG, digest


def populate(cache, catalog):
    cache = cache.resolve()
    added = 0
    for project, record in catalog.items():
        revision = record["revision"]
        if (not re.fullmatch(r"[\w-][\w.-]*/[\w-][\w.-]*", project)
                or not re.fullmatch("[0-9a-f]{40}", revision)):
            raise ValueError("expected an owner/repository and a commit ID")
        for path, expected in record["files"].items():
            if (not re.fullmatch(r"[\w.-]+(?:/[\w.-]+)*", path)
                    or any(part in (".", "..") for part in path.split("/"))
                    or not re.fullmatch("[0-9a-f]{64}", expected)):
                raise ValueError(f"{project}: invalid source path or digest")
            dest = cache / project / path
            if not dest.resolve().is_relative_to(cache):
                raise ValueError("destination outside source cache")
            if dest.exists():
                if digest(dest.read_bytes()) != expected:
                    raise ValueError(f"changed cache entry: {dest}")
                continue
            url = f"https://raw.githubusercontent.com/{project}/{revision}/{path}"
            data = subprocess.run(
                ["curl", "-q", "--proto", "=https", "--fail", "--silent", "--show-error",
                 "--max-time", "90", "--max-filesize", "5242880", url],
                stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, check=True, timeout=100).stdout
            if digest(data) != expected:
                raise ValueError("download differs from review: " + url)
            dest.parent.mkdir(parents=True, exist_ok=True)
            with dest.open("xb") as out:
                out.write(data)
            added += 1
    return added


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, required=True)
    args = parser.parse_args()
    try:
        catalog = json.loads(CATALOG.read_text())
        added = populate(args.cache, catalog)
        print(json.dumps(dict(projects=len(catalog), files=sum(len(r["files"]) for r in catalog.values()),
                              downloaded=added), sort_keys=True))
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
