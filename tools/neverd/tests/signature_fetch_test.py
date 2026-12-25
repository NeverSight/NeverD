#!/usr/bin/env python3
"""Fetch a signature archive from a local HTTP server into a temporary HOME."""

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import hashlib
import os
import subprocess
import sys
import tarfile
import tempfile
import threading
import unittest


CLI = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else None


class SignatureFetch(unittest.TestCase):
    def test_fetch_installs_verified_archive(self):
        self.assertIsNotNone(CLI)
        with tempfile.TemporaryDirectory(prefix="neverd sigs ") as directory:
            root = Path(directory)
            tree = root / "pack" / "signature"
            for name in ("pe", "elf", "macho", "features"):
                (tree / name).mkdir(parents=True)
            (tree / "pe" / "marker").write_text("ok")
            archive = root / "neverd-3389.0.1-signatures.tar.xz"
            with tarfile.open(archive, "w:xz") as tar:
                tar.add(tree, arcname="signature")
            digest = hashlib.sha256(archive.read_bytes()).hexdigest()
            sums = f"{digest}  {archive.name}\n".encode()
            payload = archive.read_bytes()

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

            server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            self.addCleanup(server.server_close)
            self.addCleanup(server.shutdown)
            base = f"http://127.0.0.1:{server.server_address[1]}"
            home = root / "home"
            home.mkdir()
            env = os.environ.copy()
            env["HOME"] = str(home)
            env["NEVERD_SIGNATURE_URL"] = f"{base}/{archive.name}"
            env["NEVERD_SIGNATURE_SUMS_URL"] = f"{base}/SHA256SUMS"
            result = subprocess.run([CLI, "sigs", "--fetch"], env=env,
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                    text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            if sys.platform == "darwin":
                installed = home / "Library/Application Support/NeverD/signature/pe/marker"
            elif sys.platform == "win32":
                local = Path(env.get("LOCALAPPDATA", home / "AppData/Local"))
                installed = local / "NeverD/signature/pe/marker"
            else:
                installed = home / ".local/share/NeverD/signature/pe/marker"
            self.assertEqual(installed.read_text(), "ok")


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
