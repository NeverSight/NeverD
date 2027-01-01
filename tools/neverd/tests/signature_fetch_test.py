#!/usr/bin/env python3
"""Fetch a signature archive into an isolated, relocatable copy of the CLI."""

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import hashlib
import json
import os
import subprocess
import sys
import tarfile
import tempfile
import threading
import unittest

from cli_files import copy_cli


CLI = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else None


def write_archive(root, name):
    tree = root / "pack" / "signature"
    for dirname in ("pe", "elf", "macho", "features"):
        (tree / dirname).mkdir(parents=True, exist_ok=True)
    (tree / "pe" / "marker").write_text("ok")
    archive = root / name
    with tarfile.open(archive, "w:xz") as tar:
        tar.add(tree, arcname="signature")
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    sums = f"{digest}  {archive.name}\n".encode()
    return archive, sums, archive.read_bytes()


class SignatureFetch(unittest.TestCase):
    def run_fetch(self, env):
        # Never test --fetch next to the real executable: it may already
        # have a multi-gigabyte production tree. Run from a different cwd.
        home = Path(env["HOME"])
        portable = home / "bin" / CLI.name
        portable.parent.mkdir()
        copy_cli(CLI, portable)
        search = {"win32": "PATH", "darwin": "DYLD_LIBRARY_PATH"}.get(
            sys.platform, "LD_LIBRARY_PATH")
        dirs = [str(CLI.parent), str(CLI.parent.parent / "lib")]
        if env.get(search):
            dirs.append(env[search])
        env[search] = os.pathsep.join(dirs)
        env["LOCALAPPDATA"] = str(home / "local")
        env["XDG_DATA_HOME"] = str(home / "data")
        env.pop("NEVERD_SIGNATURE_SHA256", None)
        env.pop("NEVERD_SIGNATURE_DIR", None)
        return subprocess.run([portable, "sigs", "--fetch", "--yes"], env=env, cwd=home,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              text=True)

    def serve(self, handler):
        server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        return f"http://127.0.0.1:{server.server_address[1]}"

    def test_fetch_installs_verified_archive(self):
        self.assertIsNotNone(CLI)
        with tempfile.TemporaryDirectory(prefix="neverd sigs ") as directory:
            root = Path(directory)
            archive, sums, payload = write_archive(
                root, "neverd-3389.0.1-signatures.tar.xz")

            class Handler(BaseHTTPRequestHandler):
                def do_GET(self):
                    if self.path.endswith("SHA256SUMS"):
                        body = sums
                    elif self.path.endswith(archive.name):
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

            base = self.serve(Handler)
            home = root / "home"
            home.mkdir()
            env = os.environ.copy()
            env["HOME"] = str(home)
            env["NEVERD_SIGNATURE_URL"] = f"{base}/{archive.name}"
            env["NEVERD_SIGNATURE_SUMS_URL"] = f"{base}/SHA256SUMS"
            result = self.run_fetch(env)
            self.assertEqual(result.returncode, 0, result.stderr)
            marker = home / "bin/signature/pe/marker"
            self.assertEqual(marker.read_text(), "ok")
            self.assertEqual(list(home.rglob("marker")), [marker])

    def test_fetch_discovers_newest_nightly_release(self):
        self.assertIsNotNone(CLI)
        with tempfile.TemporaryDirectory(prefix="neverd sigs nightly ") as directory:
            root = Path(directory)
            archive_name = "neverd-3389.0.1-nightly.20261224-signatures.tar.xz"
            archive, sums, payload = write_archive(root, archive_name)
            seen = {"accept": None, "agent": None}

            class Handler(BaseHTTPRequestHandler):
                def do_GET(self):
                    if self.path.startswith("/releases"):
                        seen["accept"] = self.headers.get("Accept")
                        seen["agent"] = self.headers.get("User-Agent")
                        body = json.dumps([
                            {"draft": True, "prerelease": True, "assets": [
                                {"name": "neverd-draft-signatures.tar.xz",
                                 "browser_download_url":
                                     f"{base}/draft-signatures.tar.xz"}
                            ]},
                            {"draft": False, "prerelease": False, "assets": [
                                {"name": "neverd-linux.tar.xz",
                                 "browser_download_url": f"{base}/linux.tar.xz"}
                            ]},
                            {"draft": False, "prerelease": True, "assets": [
                                {"name": archive_name,
                                 "browser_download_url":
                                     f"{base}/{archive_name}"},
                                {"name": "SHA256SUMS",
                                 "browser_download_url": f"{base}/SHA256SUMS"}
                            ]},
                        ]).encode()
                    elif self.path.endswith("SHA256SUMS"):
                        body = sums
                    elif self.path.endswith(archive_name):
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

            base = self.serve(Handler)
            home = root / "home"
            home.mkdir()
            env = os.environ.copy()
            env["HOME"] = str(home)
            env.pop("NEVERD_SIGNATURE_URL", None)
            env.pop("NEVERD_SIGNATURE_TAG", None)
            env.pop("NEVERD_SIGNATURE_SUMS_URL", None)
            env["NEVERD_SIGNATURE_RELEASES_API_URL"] = (
                f"{base}/releases?per_page=20")
            result = self.run_fetch(env)
            self.assertEqual(result.returncode, 0, result.stderr)
            marker = home / "bin/signature/pe/marker"
            self.assertEqual(marker.read_text(), "ok")
            self.assertEqual(list(home.rglob("marker")), [marker])
            self.assertEqual(seen["accept"], "application/vnd.github+json")
            self.assertTrue(seen["agent"])
            self.assertIn("nightly.20261224-signatures.tar.xz", result.stderr)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
