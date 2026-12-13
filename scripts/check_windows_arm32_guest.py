#!/usr/bin/env python3
"""Run original ARM32 PE exception fixtures in a headless ARMv7 Linux/Wine guest.

Supply a Debian armhf package tree with BusyBox static, Wine 11 and its libraries,
a matching armmp kernel, and Microsoft's ARM32 vcruntime140.dll. The host uses
GNU cpio and qemu-system-arm. No guest disk, shared directory or network is used.
"""

import argparse
import base64
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

if __package__:
    from .check_source_patch_pe_runtime import machine
    from .check_windows_arm_seh import MACHINES, collect_arm32, export_arm32, fixtures
else:
    from check_source_patch_pe_runtime import machine
    from check_windows_arm_seh import MACHINES, collect_arm32, export_arm32, fixtures


INIT = r"""#!/bin/busybox sh
export PATH=/bin:/sbin:/usr/lib/wine
/bin/busybox --install -s /usr/bin
set -eu
trap 'poweroff -f' EXIT
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev
exec </dev/console >/dev/console 2>&1
mkdir -p /dev/pts /dev/shm
mount -t devpts devpts /dev/pts
mount -t tmpfs tmpfs /dev/shm
hostname armtest
export HOME=/root WINEARCH=win32 WINEPREFIX=/root/wine WINEDEBUG=-all
export WINEDLLOVERRIDES="vcruntime140=n;wineboot.exe=d;winemenubuilder.exe=d;explorer.exe=d;mscoree=d;mshtml=d;winedbg.exe=d"
mkdir -p /root/wine/drive_c/windows/system32 /root/wine/dosdevices /root/wine/drive_c/users/root
ln -s ../drive_c /root/wine/dosdevices/c:
ln -s / /root/wine/dosdevices/z:
ln -s /usr/lib/arm-linux-gnueabihf/wine/arm-windows/* /root/wine/drive_c/windows/system32/
uname -a
wine --version
wineserver32 -p
cd /kit
for dir in [0-9]*; do cp /vcruntime140.dll "$dir/"; done
wine cmd /d /c run.cmd
echo ARM32-BEGIN
for f in results/*.rc results/*.out results/*.err; do
    printf 'ARM32 %s ' "${f#results/}"
    base64 "$f" | tr -d '\n'
    echo
done
echo ARM32-END
"""


def unpack(console: bytes, results: Path, count: int) -> None:
    """Accept exactly one result per fixed name. Never extract guest paths."""
    lines = console.replace(b"\r", b"").splitlines()
    if lines.count(b"ARM32-BEGIN") != 1 or lines.count(b"ARM32-END") != 1:
        raise ValueError("missing or duplicate ARM32 capture")
    expected = {f"{i}.{ext}" for i in range(count) for ext in ("rc", "out", "err")}
    captured = {}
    for line in lines[lines.index(b"ARM32-BEGIN") + 1:lines.index(b"ARM32-END")]:
        tag, name, encoded = line.decode("ascii").split(" ", 2)
        if tag != "ARM32" or name not in expected or name in captured:
            raise ValueError(f"unexpected capture record {name!r}")
        captured[name] = base64.b64decode(encoded, validate=True)
    if captured.keys() != expected:
        raise ValueError("incomplete ARM32 capture")
    results.mkdir()
    for name, data in captured.items():
        (results / name).write_bytes(data)


def prepare(root: Path, packages: Path, runtime: Path, tree: Path) -> None:
    if machine(runtime) != MACHINES["arm"]:
        raise ValueError("expected ARM32 vcruntime140.dll")
    for folder in ("proc", "sys", "dev", "tmp", "home", "run", "root", "etc", "var/log"):
        (tree / folder).mkdir(parents=True)
    for folder in ("bin", "lib", "sbin"):
        (tree / folder).symlink_to("usr/" + folder)
    for folder in ("usr/bin", "usr/lib", "usr/share/wine"):
        shutil.copytree(packages / folder, tree / folder, symlinks=True,
                        ignore=shutil.ignore_patterns("modules", "linux-image-*"))
    (tree / "usr/sbin").mkdir()
    (tree / "etc/passwd").write_text("root:x:0:0:root:/root:/bin/sh\n")
    (tree / "etc/group").write_text("root:x:0:\n")
    (tree / "etc/hosts").write_text("127.0.0.1 localhost armtest\n")
    (tree / "init").write_text(INIT, encoding="ascii")
    (tree / "init").chmod(0o755)
    shutil.copyfile(runtime, tree / "vcruntime140.dll")
    export_arm32(root, tree / "kit")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path, help="pinned corpus/windows-eh/msvc directory")
    parser.add_argument("--packages", type=Path, required=True, help="extracted armhf packages")
    parser.add_argument("--kernel", type=Path, required=True)
    parser.add_argument("--runtime", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--qemu", default="qemu-system-arm")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        tree = Path(tmp) / "ramfs"
        prepare(args.root, args.packages, args.runtime, tree)
        archive = Path(tmp) / "guest.cpio"
        names = b"".join(bytes(p.relative_to(tree)) + b"\0" for p in tree.rglob("*"))
        with archive.open("wb") as out:
            subprocess.run(["cpio", "--null", "--quiet", "-o", "-H", "newc", "--owner=0:0"],
                           cwd=tree, input=names, stdout=out, check=True)
        command = [args.qemu, "-M", "virt", "-cpu", "cortex-a15", "-m", "2048", "-smp", "3",
                   "-kernel", args.kernel, "-initrd", archive, "-nographic", "-nic", "none",
                   "-monitor", "none", "-no-reboot", "-append",
                   "console=ttyAMA0 rdinit=/init panic=-1 quiet loglevel=4"]
        console = subprocess.run(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                 timeout=900, check=True).stdout
        kit = tree / "kit"
        try:
            unpack(console, kit / "results", len(list(fixtures(args.root, "arm"))))
            report = collect_arm32(args.root, kit)
        except ValueError:
            print(console.partition(b"ARM32-BEGIN")[0].decode(errors="replace")[-2000:])
            raise
        report["evidence"] = "QEMU ARMv7 Linux / Wine"
        report["vcruntime140_sha256"] = hashlib.sha256(args.runtime.read_bytes()).hexdigest()
        report["kernel_sha256"] = hashlib.sha256(args.kernel.read_bytes()).hexdigest()
        version = re.search(rb"(?m)^wine-[^\r\n]+", console)
        if not version:
            raise ValueError("guest did not report the Wine version")
        report["wine"] = version[0].decode("ascii")
        args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f'{len(report["observations"])} ARM32 programs passed under {report["wine"]}')
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
