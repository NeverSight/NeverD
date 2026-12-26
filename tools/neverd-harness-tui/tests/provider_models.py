"""Browse a provider catalog with a real Harness runtime and a terminal."""

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sys
import tempfile
import threading
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F5, Workspace, terminal

F2, F3 = b"\x1bOQ", b"\x1bOR"


class Catalog(BaseHTTPRequestHandler):
    def do_GET(self):
        self.server.paths.append(self.path)
        self.server.auth.append(self.headers.get("Authorization"))
        if len(self.server.paths) == 1:
            self.server.requested.set()
            self.server.release.wait(timeout=10)
            entries = [{"id": "obsolete-result"}]
        else:
            entries = [{"id": "fixture-base"}, {"id": "fixture-next", "max_output_tokens": 8192}]
        body = json.dumps({"data": entries}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass  # Leaving the picker cancels the first request.

    def log_message(self, *args):
        pass


def run(tui, cli, root, server):
    env = {"PATH": os.pathsep.join((str(cli.parent), os.environ["PATH"])),
           "TERM": "xterm-256color", "XDG_CONFIG_HOME": str(root / "config"),
           "XDG_DATA_HOME": str(root / "data")}
    with patch.dict(os.environ, env):
        workspace = Workspace(str(cli), server, root)
        try:
            workspace.create({"model": "fixture-base", "followModelContext": False})
        finally:
            workspace.close()
        with terminal(tui, root) as view:
            view.expect("fixture-base")
            view.write(F2 + b"configure model provider\r")
            view.expect("F3 Browse models")
            assert not server.paths, "Opening settings should only read the stored profile"
            # Use a synthetic key for the canceled lookup only. A catalog lookup
            # must not save a new credential as a side effect.
            view.write(b"\t\t\tcatalog-check")
            view.write(F3)
            view.expect("Fetching models")
            assert server.requested.wait(timeout=5)
            view.write(b"\x1b")
            view.expect("F3 Browse models")
            view.write(b"\t\x1b[F" + b"\x7f" * len("catalog-check"))
            view.write(F3)
            view.expect("fixture-next")
            server.release.set()
            view.write(b"next\r")
            view.expect("fixture-next", "F5 Save")
            view.write(F5)
            view.expect("Model settings saved")
            view.quit()
        try:
            workspace.open()
            saved = workspace.state["modelSettings"]
            assert saved["model"] == "fixture-next"
            assert not saved["hasKey"]
            assert saved["capabilities"]["max_output_tokens"] == 8192
            assert saved["contextTokens"] == 64000
            assert server.paths == ["/models", "/models"], server.paths
            assert server.auth == ["Bearer catalog-check", None], server.auth
        finally:
            workspace.close()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp, ThreadingHTTPServer(("127.0.0.1", 0), Catalog) as server:
        server.paths, server.auth = [], []
        server.requested, server.release = threading.Event(), threading.Event()
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            run(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(tmp), server)
        finally:
            server.release.set()
            server.shutdown()
            worker.join()
