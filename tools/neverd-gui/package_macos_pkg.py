#!/usr/bin/env python3
"""Build an unsigned macOS installer package that installs bundles at fixed paths."""
from __future__ import annotations

import argparse
from pathlib import Path
import plistlib
import tempfile

from package_macos import run


def disable_relocation(bundles: list[dict]) -> None:
    for bundle in bundles:
        bundle["BundleIsRelocatable"] = False
        disable_relocation(bundle.get("ChildBundles", []))


def build(root: Path, version: str, package: Path, identifier: str = "dev.neversight.neverd") -> None:
    with tempfile.TemporaryDirectory(prefix="neverd-pkg-") as temporary:
        component = Path(temporary) / "components.plist"
        run("pkgbuild", "--analyze", "--root", root, component)
        with component.open("rb") as stream:
            bundles = plistlib.load(stream)
        disable_relocation(bundles)
        with component.open("wb") as stream:
            plistlib.dump(bundles, stream)
        run("pkgbuild", "--root", root, "--component-plist", component,
            "--identifier", identifier, "--version", version, "--install-location", "/", package)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, required=True, help="staged installer root containing Applications/")
    parser.add_argument("--version", required=True)
    parser.add_argument("--identifier", default="dev.neversight.neverd")
    parser.add_argument("package", type=Path, help="output .pkg, to be signed and notarized afterwards")
    args = parser.parse_args()
    build(args.root, args.version, args.package, args.identifier)


if __name__ == "__main__":
    main()
