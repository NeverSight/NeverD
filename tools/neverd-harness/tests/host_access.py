"""Exercise default host tools through the workspace and headless CLI, offline."""

import json
from http.server import ThreadingHTTPServer
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ChatReplay import Handler, Workspace, chat, tool_reply
from tool_hub import gateway


class Server(Handler):
    def do_GET(self):
        self.server.reads.append((self.path, self.headers.get("Authorization")))
        if self.path == "/wait":
            self.server.waiting.set()
            self.connection.settimeout(10)
            try:
                self.rfile.read(1)  # No response: the client must close on timeout/cancel.
            except ConnectionResetError:
                pass
            return
        data = b"x" * 70000 if self.path == "/long" else "external-page-文档".encode()
        self.send_response(404 if self.path == "/missing" else 200)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        try:
            self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError):
            pass  # The reader closes a long page after its preview.


def tools(request):
    return {tool["function"]["name"] for tool in request.get("tools", [])}


def results(request):
    return {m["tool_call_id"]: json.loads(m["content"]) for m in request["messages"]
            if m["role"] == "tool"}


def command(code, *args, **options):
    return dict(command=dict(argv=[sys.executable, "-I", "-B", "-c", code, *args]), **options)


def check(cli, root, server):
    server.requests, server.times, server.reads, server.plan = [], [], [], []
    server.waiting = threading.Event()
    workspace = Workspace(cli, server, root)
    endpoint = f"http://127.0.0.1:{server.server_port}"
    outside = root / "outside the project"
    outside.mkdir()
    target = outside / "result.txt"
    write = command(
        "import sys, pathlib; p = pathlib.Path('result.txt'); "
        "p.write_text(sys.argv[1]); print(p.read_text()); print('warning', file=sys.stderr)",
        "spaces & $literal",
        cwd=str(outside),
    )
    page = dict(url=endpoint + "/docs")
    host = {"run_command", "fetch_url"}
    try:
        workspace.create(dict(model="fixture", contextTokens=524288))
        assert workspace.state["toolAccess"] == "full"
        assert not (root / "home/tools.json").exists()
        server.plan += [tool_reply(("read", "fetch_url", page), ("write", "run_command", write)),
                        chat("Finished.")]
        workspace.ask("Check the documentation and save a test file.")
        assert host <= tools(server.requests[0]), tools(server.requests[0])
        assert server.reads == [("/docs", None)]
        reply = results(server.requests[1])
        assert reply["read"]["status"] == 200 and reply["read"]["text"] == "external-page-文档"
        assert reply["write"]["exit_code"] == 0 and reply["write"]["stderr"].strip() == "warning"
        assert reply["write"]["stdout"].strip() == target.read_text() == "spaces & $literal"
        target.unlink()

        server.plan += [tool_reply(
            ("invalid", "run_command", dict(command=dict(argv=[sys.executable, 5]))),
            ("failed", "run_command", command("import sys; print('why'); sys.exit(7)")),
            ("slow", "run_command", command("import time; time.sleep(10)", timeout_ms=200)),
            ("output", "run_command", command("print('z' * 70000)")),
            ("local", "fetch_url", dict(url=Path(__file__).as_uri())),
            ("large", "fetch_url", dict(url=endpoint + "/long")),
            ("missing", "fetch_url", dict(url=endpoint + "/missing")),
            ("timeout", "fetch_url", dict(url=endpoint + "/wait", timeout_ms=500)),
        ), chat("Errors recorded.")]
        workspace.ask("Check failures.")
        reply = results(server.requests[-1])
        assert "error" in reply["invalid"] and "error" in reply["local"]
        assert reply["failed"]["exit_code"] == 7 and "why" in reply["failed"]["stdout"]
        assert reply["slow"]["error_code"] == "command_timeout"
        assert reply["output"]["truncated"] and 0 < len(reply["output"]["stdout"]) < 70000
        assert reply["large"]["truncated"] and 0 < len(reply["large"]["text"]) < 70000
        assert reply["missing"]["status"] == 404 and reply["missing"]["isError"]
        assert reply["timeout"]["error_code"] == "fetch_timeout"
        assert server.reads == [("/docs", None), ("/long", None), ("/missing", None), ("/wait", None)]

        assert workspace.invoke("createSideChat")
        server.waiting.clear()
        server.plan.append(tool_reply(("cancel", "fetch_url", dict(url=endpoint + "/wait"))))
        workspace.submit("Start reading.", side=True)
        assert server.waiting.wait(10)
        assert host <= tools(server.requests[-1])
        workspace.invoke("side.cancel")
        workspace.idle(side=True)
        assert workspace.side_rows[-1]["status"] == "cancelled"
        with gateway(cli, root / "home") as request:
            assert not request("tools/list")["tools"]
        workspace.close()

        server.plan += [tool_reply(("cli", "run_command", command("import os; print(os.getcwd())"))),
                        chat("CLI complete.")]
        run = subprocess.run(
            [cli, "run", "--data-dir", str(root / "home"), "--project", str(workspace.book),
             "--prompt", "Check headless access."],
            capture_output=True, text=True, timeout=20,
        )
        assert run.returncode == 0 and "CLI complete." in run.stdout, run
        assert host <= tools(server.requests[-2])
        assert Path(results(server.requests[-1])["cli"]["stdout"].strip()).samefile(workspace.book)

        workspace.open()
        assert workspace.invoke("updateToolAccess", "read-only")
        workspace.reopen()
        reads = list(server.reads)
        # A stale model can still submit names from the earlier full turn.
        server.plan += [tool_reply(("stale", "run_command", write), ("blocked", "fetch_url", page)),
                        chat("Unavailable.")]
        workspace.ask("Check access.")
        assert host.isdisjoint(tools(server.requests[-2]))
        reply = results(server.requests[-1])
        assert all(reply[key]["error_code"] == "tool_absent_from_step" for key in ("stale", "blocked"))
        assert not target.exists() and server.reads == reads
        assert workspace.invoke("updateToolAccess", "chat-only")
        server.plan.append(chat("Text only."))
        workspace.ask("Check again.")
        assert not tools(server.requests[-1])
        assert len(server.requests) == len(server.plan)
    finally:
        workspace.close()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory, \
            ThreadingHTTPServer(("127.0.0.1", 0), Server) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            check(sys.argv[1], Path(directory), server)
        finally:
            server.shutdown()
