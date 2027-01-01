#!/usr/bin/env python3
"""Check and download NeverD updates from a local HTTP fixture."""

from http.server import BaseHTTPRequestHandler, SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import errno
import hashlib
import json
import os
import platform
import select
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import unittest

from cli_files import copy_cli


CLI = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else None


class UpdateCli(unittest.TestCase):
    def test_version_reports_the_product_and_llvm(self):
        result = self.run_cli(["--version"], os.environ.copy())
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertRegex(result.stdout.strip(),
                         r"^NeverD v[0-9]+\.[0-9]+\.[0-9]+\S* \(LLVM [0-9][^()\n]*\)$")

    def serve(self, handler):
        server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        return f"http://127.0.0.1:{server.server_address[1]}"

    def run_cli(self, args, env, executable=CLI):
        return subprocess.run([executable, *args], env=env, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True, timeout=30)

    def fixture_env(self, root, origin):
        env = os.environ.copy()
        env["HOME"] = str(root / "home")
        Path(env["HOME"]).mkdir()
        env["NEVERD_UPDATE_CACHE_DIR"] = str(root / "cache")
        env["NEVERD_UPDATE_MANIFEST_URL"] = f"{origin}/update-manifest.json"
        env["NEVERD_UPDATE_RELEASES_API_URL"] = f"{origin}/releases"
        env["NEVERD_UPDATE_HEADLESS"] = "1"
        env["NEVERD_UPDATE_CHANNEL"] = "stable"
        return env

    def terminal(self, exe, args, env, redirect=None):
        # Reap the CLI while draining its terminal: the detached update helper
        # waits for that process to exit before replacing the install.
        master, slave = os.openpty()
        self.addCleanup(os.close, master)
        streams = dict(stdin=slave, stdout=slave, stderr=slave)
        if redirect:
            streams[redirect] = subprocess.DEVNULL
        try:
            proc = subprocess.Popen([exe, *args], env=env, **streams)
        finally:
            os.close(slave)
        output = bytearray()
        deadline = time.monotonic() + 15
        with proc:
            while time.monotonic() < deadline:
                proc.poll()
                if not select.select([master], [], [], 0.05)[0]:
                    continue
                try:
                    data = os.read(master, 8192)
                except OSError as error:
                    if error.errno != errno.EIO:
                        raise
                    break
                if not data:
                    break
                output.extend(data)
            else:
                proc.kill()
                self.fail(f"update terminal did not close: {output!r}")
        self.assertEqual(proc.returncode, 0, output)
        return output.decode().replace("\r\n", "\n")

    def portable_fixture(self):
        temp = tempfile.TemporaryDirectory(prefix="neverd hint ' ")
        self.addCleanup(temp.cleanup)
        root = Path(temp.name).resolve()
        feed = root / "feed"
        feed.mkdir()

        class Handler(SimpleHTTPRequestHandler):
            def __init__(self, *args, **kwargs):
                super().__init__(*args, directory=str(feed), **kwargs)

            def log_message(self, *args):
                pass

        origin = self.serve(Handler)
        env = self.fixture_env(root, origin)
        env.pop("CI", None)
        env.pop("NEVERD_UPDATE_HEADLESS")
        env["NO_PROXY"] = env["no_proxy"] = "127.0.0.1"
        lib_path = "DYLD_LIBRARY_PATH" if sys.platform == "darwin" else "LD_LIBRARY_PATH"
        paths = [str(CLI.parent), str(CLI.parent.parent / "lib")]
        if env.get(lib_path):
            paths.append(env[lib_path])
        env[lib_path] = os.pathsep.join(paths)
        exe = root / "installation/bin/neverd"
        exe.parent.mkdir(parents=True)
        copy_cli(CLI, exe)
        skill = exe.parent / "skills/neverd-cli/SKILL.md"
        platform_id = ("macos-arm64" if sys.platform == "darwin" else
                       "linux-arm64" if platform.machine().lower() in ("arm64", "aarch64")
                       else "linux-x86_64")
        (feed / "update-manifest.json").write_text(
            json.dumps({"release_id": "9999.0.0", "assets": []}))
        check = self.run_cli(["--check-update"], env, exe)
        self.assertEqual(check.returncode, 0, check.stderr)
        release = check.stdout.split("Release ID: ")[1].splitlines()[0]
        return exe, skill, env, feed, origin, f"neverd-{release}-cli-{platform_id}.tar.xz"

    @unittest.skipUnless(hasattr(os, "openpty"), "requires a pseudo-terminal")
    def test_legacy_upgrade_only_notifies_the_first_human_session(self):
        exe, skill, env, _, _, name = self.portable_fixture()
        skill.parent.mkdir(parents=True)
        skill.write_text("skill")
        self.assertNotIn("AI skill:", self.terminal(exe, ["--version"], env))
        # Older helpers retain the matching archive but have no hint receipt.
        cache = Path(env["NEVERD_UPDATE_CACHE_DIR"])
        archive = cache / name
        archive.write_bytes(b"cached release")
        skill.unlink()
        self.assertNotIn("AI skill:", self.terminal(exe, ["--version"], env))
        skill.write_text("skill")
        for fd in ("stdin", "stdout", "stderr"):
            self.assertNotIn("AI skill:", self.terminal(exe, ["--version"], env, fd))
        for flag in ("CI", "NEVERD_UPDATE_HEADLESS"):
            self.assertNotIn("AI skill:", self.terminal(exe, ["--version"], dict(env, **{flag: "1"})))
        for args in (["--check-update"], ["update", "--check"]):
            self.assertNotIn("AI skill:", self.terminal(exe, args, env))
        for args in (["identify", exe, "--json"], ["isa", "--arch=x86_64", "mov", "--json"],
                     ["objdump", "--capabilities"]):
            json.loads(self.terminal(exe, args, env))
        first = self.terminal(exe, ["identify", exe], env)
        self.assertEqual(first.count(f"AI skill: {skill}\n"), 1, first)
        self.assertNotIn("AI skill:", self.terminal(exe, ["--version"], env))

    @unittest.skipUnless(hasattr(os, "openpty"), "requires a pseudo-terminal")
    def test_update_announces_only_the_installed_skill_after_the_swap(self):
        exe, skill, env, feed, origin, name = self.portable_fixture()
        # Advertise a newer synthetic release but use the running build's
        # archive name so the next launch sees the same legacy evidence.
        archive = feed / name
        payload = feed / "release/bin"
        payload.mkdir(parents=True)
        (payload / "neverd").write_bytes(b"new executable")
        for args, has_skill, show in ((["update", "--yes"], True, False),
                                      (["update"], True, True),
                                      (["update"], False, False)):
            entry = payload / "skills/neverd-cli/SKILL.md"
            if has_skill:
                entry.parent.mkdir(parents=True, exist_ok=True)
                entry.write_text("updated")
            else:
                entry.unlink()
            with tarfile.open(archive, "w:xz", preset=0) as tar:
                tar.add(payload, arcname="release/bin")
            manifest = {"release_id": "9999.0.0", "assets": [{
                "name": archive.name, "url": f"{origin}/{archive.name}",
                "sha256": hashlib.sha256(archive.read_bytes()).hexdigest(),
            }]}
            (feed / "update-manifest.json").write_text(json.dumps(manifest))
            output = self.terminal(exe, args, env)
            self.assertIn("Applying the portable update", output)
            self.assertEqual(exe.read_bytes(), b"new executable", output)
            self.assertEqual(skill.is_file(), has_skill, output)
            self.assertEqual(output.count("AI skill:"), int(show), output)
            if show:
                self.assertIn(f"AI skill: {skill}\n", output)
            copy_cli(CLI, exe)
            if show:
                self.assertNotIn("AI skill:", self.terminal(exe, ["--version"], env))

    def test_check_update_defaults_to_nightly_on_dev_builds(self):
        self.assertIsNotNone(CLI)
        with tempfile.TemporaryDirectory(prefix="neverd update default ") as directory:
            root = Path(directory)
            manifest = {
                "tag": "v3389.9.9-nightly.20261225",
                "release_id": "3389.9.9-nightly.20261225",
                "commit": "abcdef123456",
                "notes": "fixture",
                "html_url": "https://example.test/nightly",
                "assets": [],
            }

            class Handler(BaseHTTPRequestHandler):
                def do_GET(self):
                    if self.path.endswith("update-manifest.json"):
                        body = json.dumps(manifest).encode()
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
            env = self.fixture_env(root, origin)
            env.pop("NEVERD_UPDATE_CHANNEL", None)
            result = self.run_cli(["--check-update"], env)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("Channel: nightly", result.stdout)
            self.assertIn("Available: 3389.9.9-nightly.20261225", result.stdout)

    def test_check_update_reports_newer_release(self):
        self.assertIsNotNone(CLI)
        with tempfile.TemporaryDirectory(prefix="neverd update ") as directory:
            root = Path(directory)
            manifest = {
                "tag": "v3389.9.9",
                "release_id": "3389.9.9",
                "commit": "abcdef123456",
                "notes": "fixture",
                "html_url": "https://example.test/release",
                "assets": [],
            }

            class Handler(BaseHTTPRequestHandler):
                def do_GET(self):
                    if self.path.endswith("update-manifest.json"):
                        body = json.dumps(manifest).encode()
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
            env = self.fixture_env(root, origin)
            for args in (["--check-update"], ["update", "--check"]):
                result = self.run_cli(args, env)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("Release ID:", result.stdout)
                self.assertIn("Install mode:", result.stdout)
                gui_name = "neverd-gui.exe" if sys.platform == "win32" else "neverd-gui"
                if not (CLI.parent / gui_name).exists() and "NeverD.app" not in str(CLI):
                    expected = {"darwin": "MacOSCliTar", "win32": "WindowsCliZip"}.get(
                        sys.platform, "LinuxCliTar")
                    self.assertIn(f"Install mode: {expected}", result.stdout)
                self.assertIn("Channel: stable", result.stdout)
                self.assertIn("Update available: yes", result.stdout)
                self.assertIn("Available: 3389.9.9", result.stdout)

    def test_check_falls_back_to_releases_api(self):
        self.assertIsNotNone(CLI)
        with tempfile.TemporaryDirectory(prefix="neverd update api ") as directory:
            root = Path(directory)

            class Handler(BaseHTTPRequestHandler):
                def do_GET(self):
                    if self.path.startswith("/releases"):
                        body = json.dumps([{
                            "tag_name": "v3389.9.8",
                            "draft": False,
                            "body": "api",
                            "html_url": "https://example.test/api",
                            "assets": [],
                        }]).encode()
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
            env = self.fixture_env(root, origin)
            result = self.run_cli(["--check-update"], env)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("Available: 3389.9.8", result.stdout)

    def test_update_verifies_sha256_and_rejects_mismatch(self):
        self.assertIsNotNone(CLI)
        with tempfile.TemporaryDirectory(prefix="neverd update dl ") as directory:
            root = Path(directory)
            executable = CLI
            if sys.platform == "linux":
                # A CMake build tree refuses to launch the portable helper.
                # Exercise its pipe handoff in a disposable CLI installation.
                executable = root / "portable" / "bin" / "neverd"
                executable.parent.mkdir(parents=True)
                copy_cli(CLI, executable)
            payload = b"portable-or-package-bytes"
            digest = hashlib.sha256(payload).hexdigest()
            machine = platform.machine().lower()
            arm = machine in ("arm64", "aarch64")
            gui_name = "neverd-gui.exe" if sys.platform == "win32" else "neverd-gui"
            cli_only = not (executable.parent / gui_name).exists()
            if cli_only:
                names = {
                    "darwin": "neverd-3389.9.7-cli-macos-arm64.tar.xz",
                    "win32": ("neverd-3389.9.7-cli-windows-arm64.zip" if arm
                              else "neverd-3389.9.7-cli-windows-x64.zip"),
                }
                archive = names.get(
                    sys.platform,
                    "neverd-3389.9.7-cli-linux-arm64.tar.xz" if arm
                    else "neverd-3389.9.7-cli-linux-x86_64.tar.xz")
                modes = {
                    "darwin": "MacOSCliTar",
                    "win32": "WindowsCliZip",
                }
                mode = modes.get(sys.platform, "LinuxCliTar")
            else:
                names = {
                    "darwin": ("neverd-macos-arm64.tar.xz" if arm
                               else "neverd-macos-x86_64.tar.xz"),
                    "win32": ("neverd-windows-arm64.zip" if arm
                              else "neverd-windows-x64.zip"),
                }
                archive = names.get(
                    sys.platform,
                    "neverd-linux-arm64.tar.xz" if arm
                    else "neverd-linux-x86_64.tar.xz")
                modes = {
                    "darwin": "MacOSPortableTar",
                    "win32": "WindowsPortableZip",
                }
                mode = modes.get(sys.platform, "LinuxPortableTar")
            manifest = {
                "tag": "v3389.9.7",
                "release_id": "3389.9.7",
                "commit": "feedface",
                "notes": "download",
                "html_url": "https://example.test/dl",
                "assets": [{
                    "name": archive,
                    "url": "PLACEHOLDER",
                    "size": len(payload),
                    "sha256": digest,
                    "install_modes": [mode, "MacOSSignedPkg", "LinuxDeb",
                                      "LinuxArch", "LinuxPortableTar",
                                      "MacOSPortableTar",
                                      "WindowsPortableZip", "LinuxCliTar",
                                      "MacOSCliTar", "WindowsCliZip"],
                }],
            }

            class Handler(BaseHTTPRequestHandler):
                origin = ""

                def do_GET(self):
                    if self.path.endswith("update-manifest.json"):
                        body = json.dumps(manifest).encode()
                    elif self.path.endswith(archive):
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
            manifest["assets"][0]["url"] = f"{origin}/{archive}"
            env = self.fixture_env(root, origin)
            if executable != CLI:
                paths = [str(CLI.parent), str(CLI.parent.parent / "lib")]
                if env.get("LD_LIBRARY_PATH"):
                    paths.append(env["LD_LIBRARY_PATH"])
                env["LD_LIBRARY_PATH"] = os.pathsep.join(paths)
            result = self.run_cli(["update", "--yes"], env, executable)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
            if executable != CLI:
                self.assertIn("Applying the portable update after this process exits.", result.stdout)
            cached = Path(env["NEVERD_UPDATE_CACHE_DIR"]) / archive
            self.assertTrue(cached.is_file(), result.stdout + result.stderr)
            self.assertEqual(cached.read_bytes(), payload)
            self.assertIn("Verified download:", result.stdout)

            manifest["assets"][0]["sha256"] = "00" * 32
            mismatch = self.run_cli(["update", "--apply"], env, executable)
            self.assertNotEqual(mismatch.returncode, 0)
            self.assertIn("SHA256SUMS", mismatch.stderr)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
