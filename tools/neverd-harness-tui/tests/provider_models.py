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
        cancelled = len(self.server.paths) == 1
        if cancelled:
            self.server.requested.set()
            self.server.release.wait(timeout=10)
            entries = [{"id": "obsolete-result"}]
        else:
            entries = [{"id": "fixture-base"}, {"id": "fixture-next", "max_output_tokens": 8192},
                       {"id": "中文模型"}]
        body = json.dumps({"data": entries}).encode()
        try:
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            if not cancelled:  # Leaving the picker cancels only the first request.
                raise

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

        # Leave the old ASCII cursor one byte into the ID. If the picker
        # retains that offset, the next edit splits the first Chinese glyph.
        with terminal(tui, root) as view:
            view.expect("fixture-next")
            view.write(F2 + b"configure model provider\r")
            view.expect("F3 Browse models")
            view.write(b"\t\t\x1b[H\x1b[C" + F3)
            view.expect("中文模型")
            view.write("中文\r".encode())
            view.expect("F5 Save")
            view.write("-备用".encode() + F5)
            view.expect("Model settings saved")
            view.quit()
        with terminal(tui, root, columns=42, rows=12, language="zh-CN") as narrow:
            narrow.expect("就绪")
            narrow.write(F2 + "配置模型服务".encode() + b"\r")
            narrow.expect("F3 模型", "F5 保存", "Esc 返回")
            narrow.write(b"\x1b")
            # ConPTY enables bracketed paste directly. This POSIX fixture
            # withholds DECRQM, so Enter edits the draft there.
            send = "Enter" if os.name == "nt" else "F5"
            narrow.expect("就绪", f"{send} 发送/排队", "中文模型-备用")
            narrow.quit()
        try:
            workspace.open()
            model = workspace.state["modelSettings"]["model"]
            assert model == "中文模型-备用", repr(model)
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
