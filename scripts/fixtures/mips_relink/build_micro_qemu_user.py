#!/usr/bin/env python3
"""Build the six Linux-user MIPS interpreters with the recorded microMIPS CPU models."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
from urllib.parse import quote
from urllib.request import urlopen


SOURCE_PACKAGE = "https://launchpad.net/ubuntu/+archive/primary/+sourcefiles/qemu/1:8.2.2+ds-0ubuntu1.18/"
EMULATORS = ("mips", "mipsel", "mipsn32", "mipsn32el", "mips64", "mips64el")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--unicorn", type=Path, help="source at the supplemental model revision")
    args = parser.parse_args()
    project = Path(__file__).resolve().parents[3]
    record = json.loads((project / "docs/evidence/mips-elf-relink-linux-2026-11-29.json").read_bytes())
    sources = record["supplemental_model"]["source_archive_sha256"]
    with TemporaryDirectory(prefix="neverd-qemu-user-") as temp:
        root = Path(temp)
        for name, expected in sources.items():
            with urlopen(SOURCE_PACKAGE + quote(name), timeout=120) as response:
                with (root / name).open("wb") as dst:
                    shutil.copyfileobj(response, dst)
            with (root / name).open("rb") as src:
                if hashlib.file_digest(src, "sha256").hexdigest() != expected:
                    raise ValueError(f"{name} differs from the qualified Ubuntu source package")
        dsc, = root.glob("*.dsc")
        source = root / "qemu"
        subprocess.run(["dpkg-source", "--no-check", "-x", dsc, source], check=True)
        generated = root / "model"
        generator = Path(__file__).with_name("linux_micro64_model.py")
        subprocess.run([sys.executable, generator, source, args.unicorn or project / "third_party/unicorn", generated], check=True)
        shutil.copytree(generated, source, dirs_exist_ok=True)
        build = root / "build"
        build.mkdir()
        subprocess.run([source / "configure", "--target-list=" + ",".join(n + "-linux-user" for n in EMULATORS),
                        "--disable-docs", "--disable-install-blobs", "--disable-guest-agent", "--disable-tools", "--disable-plugins",
                        "--disable-download", "--disable-capstone", "--disable-werror"], cwd=build, check=True)
        programs = ["qemu-" + name for name in EMULATORS]
        subprocess.run(["ninja", "-j", str(args.jobs), *programs], cwd=build, check=True)
        args.output.mkdir(exist_ok=True, parents=True)
        for name in programs:
            subprocess.run(["strip", "-o", args.output / name, build / name], check=True)


if __name__ == "__main__":
    main()
