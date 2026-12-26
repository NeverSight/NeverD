"""Check the packaged updater against a loopback manifest and cancel installation."""

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sys
import threading
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import Workspace, run_fixture, terminal
from terminal_workspace import command, ESC


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [], [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Updates fixture")
        ws.invoke("setDraft", "Still here")
    finally:
        ws.close()
    requests = []

    started, release = threading.Event(), threading.Event()

    class Manifest(BaseHTTPRequestHandler):
        def do_GET(self):
            requests.append(self.path)
            if self.path != "/update-manifest.json":
                self.send_error(404)
                return
            if len(requests) == 1:
                started.set()
                release.wait(12)
                self.close_connection = True
                return
            body = json.dumps({
                "tag": "v3389.9.9", "release_id": "3389.9.9",
                "commit": "abcdef123456", "notes": "local fixture",
                "html_url": "https://example.invalid/release", "assets": [],
            }).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, format, *args):
            pass

    settings = root / "config/NeverSight/NeverD.conf"
    settings.parent.mkdir(exist_ok=True, parents=True)
    settings.write_text("[updates]\nchannel=stable\nautoCheck=false\n", encoding="utf-8")
    with ThreadingHTTPServer(("127.0.0.1", 0), Manifest) as updates:
        thread = threading.Thread(target=updates.serve_forever, daemon=True)
        thread.start()
        origin = f"http://127.0.0.1:{updates.server_port}"
        env = {
            "NEVERD_UPDATE_MANIFEST_URL": origin + "/update-manifest.json",
            "NEVERD_UPDATE_RELEASES_API_URL": origin + "/releases",
            "NEVERD_UPDATE_HEADLESS": "1",
            "NEVERD_UPDATE_CACHE_DIR": str(root / "cache"),
            "NEVERD_UPDATE_CHANNEL": "stable",
        }
        try:
            with patch.dict(os.environ, env), terminal(tui, root) as view:
                view.expect("Still here")
                command(view, "updates", "Check for Updates", "Stable")
                assert requests == []
                view.write(b"\r")
                view.expect("Checking for updates", "Cancel")
                assert started.wait(10)
                view.write(b"\r")
                cancelled = view.expect("Check for Updates", "cancelled")
                assert "Download" not in cancelled
                release.set()
                view.write(b"\r")
                view.expect("Available: 3389.9.9", "Skip this version")
                view.write(b"download\r")
                view.expect("Close the workspace and run the NeverD updater?", "Y Confirm")
                view.write(ESC)
                view.expect("Check for Updates", "Available: 3389.9.9")
                view.write(ESC)
                view.expect("Workspace settings")
                view.write(ESC)
                view.expect("Still here")
                view.quit()
        finally:
            release.set()
            updates.shutdown()
            thread.join()
    assert requests == ["/update-manifest.json"] * 2, requests
    assert not server.requests


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
