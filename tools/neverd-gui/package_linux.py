"""Wrap the verified Linux desktop archive for Debian, Ubuntu or Arch Linux."""

import argparse
import os
from pathlib import Path
import re
import shlex
import stat
import subprocess
from tempfile import TemporaryDirectory


def system_layout(archive, root):
    """Keep the complete portable tree together and expose its desktop entries."""
    opt = root / "opt"
    opt.mkdir(parents=True)
    subprocess.run(["cmake", "-E", "tar", "xf", archive], cwd=opt, check=True)
    product = opt / "neverd"
    (opt / archive.name.removesuffix(".tar.xz")).rename(product)
    commands = ["neverd", "neverd-gui", "neverd-mcp"]
    if (product / "bin/neverd-harness-gui").is_file():
        commands.extend(["neverd-harness", "neverd-harness-gui"])
    commands.extend(name for name in ("neverd-cli", "neverd-harness-tui", "neverd-harness-python",
                                      "neverd-worker", "neverd-plugin-host", "neverd-web-mcp")
                    if (product / "bin" / name).is_file())
    commands.extend(name for name in ("nd", "nd-gui", "ndh", "ndh-gui", "ndh-tui")
                    if (product / "bin" / name).is_symlink())
    public_files = [Path("bin") / command for command in commands]
    for desktop in (product / "share/applications").glob("neverd-*.desktop"):
        name = desktop.stem
        public_files.extend([desktop.relative_to(product),
                             Path("share/icons/hicolor/scalable/apps") / (name + ".svg"),
                             Path("share/mime/packages") / (name + ".xml")])
    for relative in public_files:
        source = product / relative
        if not source.is_file():
            raise FileNotFoundError(source)
        link = root / "usr" / relative
        link.parent.mkdir(parents=True, exist_ok=True)
        link.symlink_to(os.path.relpath(source, link.parent))


def installed_size(root):
    """Match dpkg-gencontrol's KiB estimate without reading or following links."""
    size = 1  # The package root itself.
    hardlinks = set()
    pending = [os.fspath(root)]
    control = os.fspath(root / "DEBIAN")
    while pending:
        with os.scandir(pending.pop()) as entries:
            for entry in entries:
                if entry.path == control:
                    continue
                info = entry.stat(follow_symlinks=False)
                if stat.S_ISREG(info.st_mode) or stat.S_ISLNK(info.st_mode):
                    if info.st_nlink > 1:
                        key = (info.st_dev, info.st_ino)
                        if key in hardlinks:
                            continue
                        hardlinks.add(key)
                    size += (info.st_size + 1023) // 1024
                else:
                    size += 1
                    if stat.S_ISDIR(info.st_mode):
                        pending.append(entry.path)
    return size


def build_deb(work, version, glibc, target_arch=None):
    # Cross-built archives use the requested target rather than the build host.
    arch = {"x86_64": "amd64", "amd64": "amd64", "x64": "amd64",
            "aarch64": "arm64", "arm64": "arm64"}.get(target_arch)
    if arch is None:
        arch = subprocess.check_output(["dpkg", "--print-architecture"], text=True).strip()
    # Debian uses a hyphen to separate the upstream version from the package revision.
    nightly = re.fullmatch(r".+[-.]nightly\.[0-9]{8}", version) is not None
    version = version.replace("-", ".")
    size = installed_size(work / "root")
    control = work / "root/DEBIAN"
    control.mkdir()
    maintainer = os.environ.get("DEBEMAIL", "NeverD contributors <NeverSight@users.noreply.github.com>")
    (control / "control").write_text(
        f"Package: neverd\nVersion: {version}-1\nArchitecture: {arch}\n"
        f"Maintainer: {maintainer}\nSection: devel\nPriority: optional\nInstalled-Size: {size}\n"
        f"Depends: libc6 (>= {glibc}), libgl1, libegl1, libopengl0, libvulkan1\n"
        "Homepage: https://github.com/NeverSight/NeverD\n"
        "Description: Native binary analysis CLI and Qt workbench\n", encoding="utf-8")
    if nightly:
        output = work / f"neverd_{version}_{arch}.deb"
    else:
        output = work / f"neverd_{version}-1_{arch}.deb"
    subprocess.run(["dpkg-deb", "--build", "--root-owner-group", work / "root", output], check=True)
    return output


def build_arch(work, version, arch, glibc):
    recipe = Path(__file__).with_name("PKGBUILD.in").read_text(encoding="utf-8")
    (work / "PKGBUILD").write_text(recipe.replace("@VERSION@", shlex.quote(version))
                                  .replace("@ARCH@", shlex.quote(arch))
                                  .replace("@GLIBC@", shlex.quote("glibc>=" + glibc)), encoding="utf-8")
    env = dict(os.environ, PKGDEST=str(work), PKGEXT=".pkg.tar.zst")
    # makepkg refuses a PKGBUILD whose arch differs from the build host unless
    # CARCH names the target, which a cross-built arm64 package needs on x86_64.
    carch = {"aarch64": "aarch64", "arm64": "aarch64",
             "x86_64": "x86_64", "amd64": "x86_64"}.get(arch)
    if carch:
        env["CARCH"] = carch
    subprocess.run(["makepkg", "--nodeps"], cwd=work, env=env, check=True)
    return work / f"neverd-{version}-1-{arch}.pkg.tar.zst"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("format", choices=("deb", "arch"))
    parser.add_argument("archive", type=Path)
    parser.add_argument("--version", required=True)
    parser.add_argument("--arch", required=True)
    args = parser.parse_args()
    archive = args.archive.resolve(strict=True)
    # These native packages use the same libc baseline as their build host.
    libc = os.confstr("CS_GNU_LIBC_VERSION").split()[1]
    with TemporaryDirectory(dir=archive.parent, prefix=".neverd-package-") as directory:
        work = Path(directory)
        system_layout(archive, work / "root")
        if args.format == "deb":
            output = build_deb(work, args.version, libc, args.arch)
        else:
            output = build_arch(work, args.version, args.arch, libc)
        destination = archive.parent / output.name
        output.replace(destination)
        print(destination)


if __name__ == "__main__":
    main()
