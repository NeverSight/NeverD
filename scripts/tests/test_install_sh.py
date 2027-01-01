#!/usr/bin/env python3
"""Local release fixture tests for install.sh."""

from __future__ import annotations

import hashlib
import io
import json
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import subprocess
import tarfile
import tempfile
import threading
import unittest

REPO = Path(__file__).resolve().parents[2]
INSTALLER = REPO / "install.sh"


def cli_companions() -> tuple[str, ...]:
    return ("bin/libneverd.dylib" if os.uname().sysname == "Darwin" else "bin/libneverd.so",
            "bin/neverd-worker", "bin/neverd-mcp", "bin/neverd-web-mcp", "bin/neverd-plugin-host",
            "bin/skills/neverd-cli/SKILL.md",
            "bin/skills/neverd-cli/references/language-recovery.md")


def make_previous_install(prefix: Path) -> None:
    for name in ("bin/neverd", "bin/neverd-cil", *cli_companions()):
        target = prefix / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(b"old")


def host_asset(release_id: str) -> str:
    machine = os.uname().machine.lower()
    arch = "arm64" if machine in {"arm64", "aarch64"} else "x86_64"
    system = os.uname().sysname.lower()
    if system == "darwin":
        return f"neverd-{release_id}-cli-macos-arm64.tar.xz"
    return f"neverd-{release_id}-cli-linux-{arch}.tar.xz"


def make_cli_archive(path: Path, release_id: str, *, include_skill: bool = True) -> None:
    root = f"neverd-{release_id}-cli-fixture"
    with tarfile.open(path, "w:xz") as archive:
        payload = b"#!/bin/sh\necho neverd-cli\n"
        info = tarfile.TarInfo(f"{root}/bin/neverd")
        info.size = len(payload)
        info.mode = 0o755
        archive.addfile(info, io.BytesIO(payload))
        content = release_id.encode()
        for name in ("README.md", *cli_companions()):
            if not include_skill and name.startswith("bin/skills/"):
                continue
            member = tarfile.TarInfo(f"{root}/{name}")
            member.size = len(content)
            archive.addfile(member, io.BytesIO(content))


class InstallShTests(unittest.TestCase):
    def serve(self, handler):
        server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        return f"http://127.0.0.1:{server.server_address[1]}"

    def test_installs_from_channel_manifest_and_preserves_user_data(self):
        release_id = "3389.9.9-nightly.20261225"
        asset = host_asset(release_id)
        with tempfile.TemporaryDirectory(prefix="neverd-install-sh-") as directory:
            root = Path(directory).resolve()
            archive = root / asset
            make_cli_archive(archive, release_id)
            digest = hashlib.sha256(archive.read_bytes()).hexdigest()
            payload = archive.read_bytes()

            class Handler(BaseHTTPRequestHandler):
                origin = ""

                def do_GET(self):
                    if self.path.endswith("update-manifest.json"):
                        body = json.dumps({
                            "tag": f"v{release_id}",
                            "release_id": release_id,
                            "assets": [{
                                "name": asset,
                                "url": f"{self.origin}/{asset}",
                                "sha256": digest,
                                "install_modes": ["LinuxCliTar", "MacOSCliTar"],
                            }],
                        }).encode()
                    elif self.path.endswith(asset):
                        body = payload
                    else:
                        self.send_error(404)
                        return
                    self.send_response(200)
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)

                def log_message(self, format, *args):
                    return

            origin = self.serve(Handler)
            Handler.origin = origin
            install_dir = root / "NeverD CLI"
            make_previous_install(install_dir)
            (install_dir / "plugins").mkdir(parents=True)
            (install_dir / "plugins" / "keep.txt").write_text("keep\n", encoding="utf-8")
            env = os.environ.copy()
            env["HOME"] = str(root / "home")
            Path(env["HOME"]).mkdir()
            env["CODEX_HOME"] = str(root / "home/.codex")
            env["NEVERD_INSTALL_DIR"] = install_dir.name
            env.pop("NEVERD_VERSION", None)
            env["NEVERD_CHANNEL"] = "nightly"
            env["NEVERD_NO_MODIFY_PATH"] = "1"
            env["NEVERD_UPDATE_MANIFEST_URL"] = f"{origin}/update-manifest.json"
            result = subprocess.run(["sh", str(INSTALLER)], cwd=root, env=env,
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                    text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn(b"neverd-cli", (install_dir / "bin/neverd").read_bytes())
            self.assertFalse((install_dir / "bin/neverd-cil").exists())
            for name in cli_companions():
                self.assertEqual((install_dir / name).read_bytes(), release_id.encode(), name)
            self.assertEqual((install_dir / "plugins" / "keep.txt").read_text(encoding="utf-8"),
                             "keep\n")
            self.assertIn("Checksum verified.", result.stdout)
            skill = install_dir / "bin/skills/neverd-cli/SKILL.md"
            self.assertIn(f"AI skill: {skill}", result.stdout.splitlines())
            self.assertFalse((root / "home/.agents").exists())
            self.assertFalse((root / "home/.codex").exists())

    def test_pinned_release_without_skill_omits_hint(self):
        release_id = "3389.0.1"
        with tempfile.TemporaryDirectory(prefix="neverd-install-legacy-") as directory:
            root = Path(directory)
            release = root / f"v{release_id}"
            release.mkdir()
            archive = release / host_asset(release_id)
            make_cli_archive(archive, release_id, include_skill=False)
            digest = hashlib.sha256(archive.read_bytes()).hexdigest()
            (release / "SHA256SUMS").write_text(f"{digest}  {archive.name}\n", encoding="ascii")
            env = dict(os.environ, HOME=str(root), NEVERD_VERSION=release_id, NEVERD_CHANNEL="stable",
                       NEVERD_DOWNLOAD_BASE=root.as_uri(), NEVERD_NO_MODIFY_PATH="1")
            env.pop("NEVERD_INSTALL_DIR", None)
            result = subprocess.run(["sh", str(INSTALLER)], env=env, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertTrue((root / ".neverd/bin/neverd").is_file())
            self.assertNotIn("AI skill:", result.stdout)

    def test_rejects_checksum_mismatch(self):
        release_id = "3389.9.8-nightly.20261225"
        asset = host_asset(release_id)
        with tempfile.TemporaryDirectory(prefix="neverd-install-sh-bad-") as directory:
            root = Path(directory)
            archive = root / asset
            make_cli_archive(archive, release_id)
            payload = archive.read_bytes()

            class Handler(BaseHTTPRequestHandler):
                origin = ""

                def do_GET(self):
                    if self.path.endswith("update-manifest.json"):
                        body = json.dumps({
                            "tag": f"v{release_id}",
                            "release_id": release_id,
                            "assets": [{
                                "name": asset,
                                "url": f"{self.origin}/{asset}",
                                "sha256": "00" * 32,
                            }],
                        }).encode()
                    elif self.path.endswith(asset):
                        body = payload
                    else:
                        self.send_error(404)
                        return
                    self.send_response(200)
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)

                def log_message(self, format, *args):
                    return

            origin = self.serve(Handler)
            Handler.origin = origin
            env = os.environ.copy()
            env["HOME"] = str(root / "home")
            Path(env["HOME"]).mkdir()
            install_dir = root / "prefix"
            make_previous_install(install_dir)
            env["NEVERD_INSTALL_DIR"] = str(install_dir)
            env.pop("NEVERD_VERSION", None)
            env["NEVERD_NO_MODIFY_PATH"] = "1"
            env["NEVERD_UPDATE_MANIFEST_URL"] = f"{origin}/update-manifest.json"
            result = subprocess.run(["sh", str(INSTALLER)], env=env,
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                    text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("checksum verification failed", result.stderr)
            self.assertNotIn("AI skill:", result.stdout)
            for name in ("bin/neverd", "bin/neverd-cil", *cli_companions()):
                self.assertEqual((install_dir / name).read_bytes(), b"old", name)




class InstallTerminalTests(unittest.TestCase):
    def test_installs_terminal_and_alias_into_path_directory(self):
        with tempfile.TemporaryDirectory(prefix="neverd-install-tui-") as directory:
            root = Path(directory)
            payload = root / "extract/package/bin"
            payload.mkdir(parents=True)
            for name in ("neverd", "neverd-harness-tui", "neverd-harness", "neverd-harness-python"):
                path = payload / name
                path.write_text("#!/bin/sh" + chr(10) + "echo " + name + chr(10))
                path.chmod(0o644)
            os.symlink("neverd-harness-tui", payload / "ndh-tui")
            installed = root / "installed CLI"
            home = root / "home"
            home.mkdir()
            script = INSTALLER.read_text()
            self.assertTrue(script.rstrip().endswith('main "$@"'))
            script = script.rstrip()[:-len('main "$@"')]
            script += 'install_payload "$1" "$2"' + chr(10) + 'add_to_path "$2/bin"' + chr(10)
            env = dict(os.environ, HOME=str(home), SHELL="/bin/bash", PATH="/usr/bin:/bin")
            env.pop("NEVERD_NO_MODIFY_PATH", None)
            result = subprocess.run(["sh", "-c", script, "installer", str(root / "extract"), str(installed)],
                                    env=env, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            profile = (home / ".bashrc").read_text()
            self.assertIn(str(installed / "bin"), profile)
            run_env = dict(env, PATH=str(installed / "bin") + os.pathsep + env["PATH"])
            for command in ("neverd-harness-tui", "ndh-tui"):
                output = subprocess.check_output(["sh", "-c", command], env=run_env, text=True)
                self.assertEqual(output.strip(), "neverd-harness-tui")
            self.assertEqual(os.readlink(installed / "bin/ndh-tui"), "neverd-harness-tui")

if __name__ == "__main__":
    unittest.main()
