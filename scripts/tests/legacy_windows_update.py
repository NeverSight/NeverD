"""Exercise the Windows updater already installed by the December 26/27 nightlies."""

import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

from scripts.generate_update_manifest import parse_asset


# Frozen from e696f22b1465:lib/update/PortableApply.cpp (windowsHelperScript).
# Keep its original two-step rename/move: using today's helper would mask an
# incompatible release. No process waits or relaunches in this isolated fixture.
LEGACY_APPLY = r"""
param($Archive, $InstallRoot, $Expected, [int] $PreserveUserData)
$ErrorActionPreference = 'Stop'
$Staging = "$InstallRoot.neverd-update-staging"
$Backup = "$InstallRoot.neverd-update-backup"
$Actual = (Get-FileHash -Algorithm SHA256 -Path $Archive).Hash.ToLowerInvariant()
if ($Actual -ne $Expected.ToLowerInvariant()) { throw 'archive digest mismatch' }
if (Test-Path $Staging) { Remove-Item -Recurse -Force $Staging }
New-Item -ItemType Directory -Path $Staging | Out-Null
Expand-Archive -LiteralPath $Archive -DestinationPath $Staging -Force
$Payload = $Staging
if (-not (Test-Path (Join-Path $Staging 'bin'))) {
  $Children = @(Get-ChildItem -LiteralPath $Staging)
  if ($Children.Count -eq 1 -and $Children[0].PSIsContainer) { $Payload = $Children[0].FullName }
}
if ($PreserveUserData -eq 1 -and (Test-Path -LiteralPath $InstallRoot)) {
  Get-ChildItem -LiteralPath $InstallRoot -Force | ForEach-Object {
    $Dest = Join-Path $Payload $_.Name
    if (-not (Test-Path -LiteralPath $Dest)) {
      Copy-Item -LiteralPath $_.FullName -Destination $Dest -Recurse -Force
    }
  }
}
if (Test-Path $Backup) { Remove-Item -Recurse -Force $Backup }
Rename-Item -LiteralPath $InstallRoot -NewName (Split-Path $Backup -Leaf)
try {
  Rename-Item -LiteralPath $Payload -NewName (Split-Path $InstallRoot -Leaf)
  if ((Split-Path $Payload -Parent) -ne (Split-Path $InstallRoot -Parent)) {
    Move-Item -LiteralPath $Payload -Destination $InstallRoot
  }
} catch {
  if (Test-Path $InstallRoot) { Remove-Item -Recurse -Force $InstallRoot }
  Rename-Item -LiteralPath $Backup -NewName (Split-Path $InstallRoot -Leaf)
  throw
}
if (Test-Path $Backup) { Remove-Item -Recurse -Force $Backup }
if (Test-Path $Staging) { Remove-Item -Recurse -Force $Staging }
"""


def check_legacy_windows_update(test: unittest.TestCase, archive: Path, mode: str) -> None:
    """Install the actual 1.2.3 package over a 1.2.2 fixture, not over an empty tree."""
    asset = parse_asset(str(archive), "")
    test.assertEqual(asset["install_modes"], [mode])
    cli = mode == "WindowsCliZip"
    if cli:
        test.assertIn(f"{asset['sha256']}  {archive.name}",
                      archive.with_name("SHA256SUMS").read_text().splitlines())
    shell = "powershell.exe" if sys.platform == "win32" else shutil.which("pwsh")
    if not shell:
        test.skipTest("requires PowerShell to replay the legacy Windows updater")

    with tempfile.TemporaryDirectory(prefix="neverd upgrade ") as directory:
        root = Path(directory).resolve()
        install = root / (".neverd" if cli else "NeverD 1.2.2")
        for name in ("bin/neverd.exe", "bin/neverd.dll", "bin/obsolete.exe",
                     "bin/skills/neverd-cli/SKILL.md"):
            path = install / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"1.2.2")
        if cli:
            (install / "user.txt").write_bytes(b"keep me")
        else:
            (install / "bin/neverd-gui.exe").write_bytes(b"1.2.2")

        script = root / "apply-portable-update.ps1"
        script.write_text(LEGACY_APPLY, encoding="ascii")
        result = subprocess.run(
            [shell, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
             "-File", script, archive.resolve(), install, asset["sha256"], str(int(cli))],
            cwd=root, capture_output=True, timeout=30)
        test.assertEqual(result.returncode, 0, result.stdout + result.stderr)

        with zipfile.ZipFile(archive) as package:
            expected = {item.filename: package.read(item) for item in package.infolist()
                        if not item.is_dir()}
        test.assertIn("bin/neverd.exe", expected)
        test.assertIn("bin/neverd.dll", expected)
        test.assertIn("bin/skills/neverd-cli/SKILL.md", expected)
        if cli:
            expected["user.txt"] = b"keep me"
        else:
            test.assertIn("bin/neverd-gui.exe", expected)
        actual = {p.relative_to(install).as_posix(): p.read_bytes()
                  for p in install.rglob("*") if p.is_file()}
        test.assertEqual(actual.keys(), expected.keys())
        for name, data in expected.items():
            test.assertEqual(actual[name], data, name)
        for suffix in (".neverd-update-staging", ".neverd-update-backup"):
            test.assertFalse(Path(str(install) + suffix).exists())
