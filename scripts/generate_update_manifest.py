#!/usr/bin/env python3
"""Write update-manifest.json for a NeverD GitHub release."""
from __future__ import annotations

import argparse
import json
import re
from pathlib import Path
import sys
import zipfile

if __package__:
    from .release_digest import sha256_file
else:
    from release_digest import sha256_file


INSTALL_MODES = (
    "MacOSSignedPkg",
    "MacOSPortableTar",
    "MacOSCliTar",
    "WindowsPortableZip",
    "WindowsCliZip",
    "WindowsInstaller",
    "LinuxPortableTar",
    "LinuxCliTar",
    "LinuxDeb",
    "LinuxArch",
    "Unknown",
)


def release_id_from_tag(tag: str) -> str:
    tag = tag.strip()
    if tag[:1] in "vV":
        tag = tag[1:]
    if not tag:
        raise ValueError("release tag is empty")
    return tag


def infer_modes(name: str) -> list[str]:
    lower = name.lower()
    if lower.endswith("-signatures.tar.xz"):
        return []
    cli = "-cli-" in lower
    if lower.endswith(".pkg"):
        return ["MacOSSignedPkg"]
    if "macos" in lower or lower.endswith(".tar.xz") and "darwin" in lower:
        return ["MacOSCliTar"] if cli else ["MacOSPortableTar"]
    if re.fullmatch(
        r"neverd-.+-windows-(?:x64|x86_64|amd64|arm64|aarch64)-setup\.exe",
        lower,
    ) and "-cli-" not in lower:
        return ["WindowsInstaller"]
    if lower.endswith(".zip"):
        return ["WindowsCliZip"] if cli else ["WindowsPortableZip"]
    if lower.endswith(".deb"):
        return ["LinuxDeb"]
    if lower.endswith(".pkg.tar.zst"):
        return ["LinuxArch"]
    if lower.endswith(".tar.xz"):
        return ["LinuxCliTar"] if cli else ["LinuxPortableTar"]
    return []


def build_manifest(*, channel: str, tag: str, commit: str, notes: str,
                   html_url: str, assets: list[dict]) -> dict:
    if channel not in ("stable", "nightly"):
        raise ValueError("channel must be stable or nightly")
    release_id = release_id_from_tag(tag)
    if channel == "stable" and "-nightly." in release_id:
        raise ValueError("stable channel cannot publish a nightly release_id")
    if channel == "nightly" and "-nightly." not in release_id:
        raise ValueError("nightly channel requires a nightly release_id")
    return {
        "schema": 1,
        "channel": channel,
        "tag": tag if tag[:1] in "vV" else f"v{tag}",
        "release_id": release_id,
        "commit": commit,
        "notes": notes,
        "html_url": html_url,
        "assets": assets,
    }


def parse_asset(value: str, base_url: str) -> dict:
    path = Path(value)
    mode_text = ""
    if not path.is_file():
        # A drive letter or a POSIX filename can contain a colon. Treat only
        # the final colon as the optional mode separator.
        asset_path, separator, suffix = value.rpartition(":")
        if not separator or not Path(asset_path).is_file():
            raise FileNotFoundError(path)
        path = Path(asset_path)
        mode_text = suffix
    modes = mode_text.split(",") if mode_text else infer_modes(path.name)
    for mode in modes:
        if mode not in INSTALL_MODES:
            raise ValueError(f"unknown install mode {mode}")
    if "WindowsCliZip" in modes or "WindowsPortableZip" in modes:
        # Check the final release asset, not just the packager's staging tree.
        # Older Windows clients cannot swap a versioned wrapper directory.
        try:
            with zipfile.ZipFile(path) as archive:
                executable = archive.getinfo("bin/neverd.exe")
                if not executable.file_size:
                    raise ValueError(f"{path.name}: bin/neverd.exe is empty")
        except zipfile.BadZipFile as error:
            raise ValueError(f"{path.name}: invalid Windows update ZIP: {error}") from error
        except KeyError as error:
            raise ValueError(
                f"{path.name}: Windows updates require bin/neverd.exe at the ZIP root") from error
    url = f"{base_url.rstrip('/')}/{path.name}" if base_url else path.name
    return {
        "name": path.name,
        "url": url,
        "size": path.stat().st_size,
        "sha256": sha256_file(path),
        "install_modes": modes,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--channel", required=True, choices=("stable", "nightly"))
    parser.add_argument("--tag", required=True)
    parser.add_argument("--commit", default="")
    parser.add_argument("--notes", default="")
    parser.add_argument("--notes-file", type=Path)
    parser.add_argument("--html-url", default="")
    parser.add_argument("--base-url", default="")
    parser.add_argument("--asset", action="append", default=[],
                        help="PATH or PATH:Mode,Mode")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args(argv)

    html_url = args.html_url or (
        f"https://github.com/NeverSight/NeverD/releases/tag/"
        f"{args.tag if args.tag[:1] in 'vV' else 'v' + args.tag}")
    try:
        notes = args.notes
        if args.notes_file:
            notes = args.notes_file.read_text(encoding="utf-8")
        # Reject inconsistent release metadata before reading potentially large assets.
        manifest = build_manifest(channel=args.channel, tag=args.tag,
                                  commit=args.commit, notes=notes,
                                  html_url=html_url, assets=[])
        manifest["assets"] = [parse_asset(item, args.base_url) for item in args.asset]
        args.output.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
