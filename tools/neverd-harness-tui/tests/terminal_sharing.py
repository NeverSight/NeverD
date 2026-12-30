"""Use two existing chats, explicit sharing and a loopback-only project channel."""

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import sys
from threading import Thread
from urllib.parse import parse_qs, urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F5, Workspace, run_fixture, stream, terminal
from terminal_workspace import CTRL_K, CTRL_P, CTRL_S, ESC, command

F6, F9, DOWN = b"\x1b[17~", b"\x1b[20~", b"\x1b[B"
TOKEN, AGENT_TOKEN, BOARD = "a1" * 32, "c3" * 32, "b2" * 16


class Board(BaseHTTPRequestHandler):
    """Reject one post, then drop the receipt for a reviewed answer."""

    def log_message(self, *args):
        pass

    def respond(self, data, status=200):
        body = json.dumps(data).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def check_channel(self):
        url = urlsplit(self.path)
        assert url.path == "/v1/channels/general/messages"
        self.agent = self.headers["Authorization"] == "Bearer " + AGENT_TOKEN
        assert self.agent or self.headers["Authorization"] == "Bearer " + TOKEN
        return parse_qs(url.query)

    def do_GET(self):
        query = self.check_channel()
        if self.agent:
            self.server.agent_reads.append(query)
            self.respond(dict(actor="local", owner="host", peer="editor", board=BOARD,
                              peer_listening=True,
                              channel="general", messages=[], has_more=False, next_cursor=0))
            return
        self.server.reads.append(query)
        sent = len(self.server.posts) == 2
        rows = [dict(id=1, seq=1, sender="wren", kind="question", assignee="reader",
                     body="Plain text /new [report](file:///example)", answered=sent, reply_to=0)]
        if sent:
            rows.append(dict(id=2, seq=2, sender="reader", kind="answer",
                             body="Reviewed answer", answered=False, reply_to=1))
        after = int(query.get("after", ["0"])[0])
        rows = [item for item in rows if item["seq"] > after]
        if "tasks" in query:
            rows = [] if sent else rows[:1]
        self.respond(dict(actor="reader", owner="", board=BOARD, channel="general",
                          messages=rows, has_more=False,
                          next_cursor=rows[-1]["seq"] if rows else after))

    def do_POST(self):
        assert not self.check_channel()
        assert self.headers["If-Match"] == '"' + BOARD + '"'
        key = self.headers["Idempotency-Key"]
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if self.agent:
            self.server.tasks.append(body)
            self.respond(dict(body, id=3, sender="local", thread_id=0), 201)
            return
        if body["kind"] == "message":
            self.server.rejected.append(body)
            self.respond({}, 409)
            return
        self.server.posts.append((key, body))
        if len(self.server.posts) == 1:
            self.respond({}, 503)
        else:
            self.respond(dict(id=2, sender="reader"), 201)


def automatic(view):
    view.write(F9)
    view.expect("F3 Browse models", "deepseek-flash")
    view.write(F6)
    view.expect("[ ] Automatic (by model)")
    view.write(b"automatic (by model)\r")
    view.expect("Fallback protocol", "chat-completions", "Automatic (by model)")
    view.write(F5)
    view.expect("Model settings saved")
    view.write(F9 + F6)
    view.expect("[✓] Automatic (by model)")
    view.write(b"automatic (by model)\r")
    assert "Fallback protocol" not in view.expect("F3 Browse models")
    view.write(ESC)
    view.expect("Primary journal", "private draft")


def join(view, mode, topic):
    command(view, "coordination", "Independent · no sharing")
    view.write(b"\r")
    view.expect("This chat", "Shared label")
    view.write(b"\r" + mode.encode() + b"\r")
    view.expect("This chat", mode)
    view.write(DOWN + b"\r")
    view.expect("Enter Apply")
    view.write(topic.encode() + b"\r")
    view.expect("This chat", topic)
    view.write(F5)
    view.expect("Y Confirm", "No chat text or drafts", topic)
    view.write(b"y")
    return view.expect("Shared work · you are", topic)


def local_peers(view):
    screen = join(view, "Collaborate", "alpha")
    assert "then ask a question there." in screen
    view.write(b"cross-machine\r")
    view.expect("NeverD Collab server", "general")
    view.write(ESC)
    view.expect("Shared work", "alpha")
    view.write(ESC)
    view.expect("Primary journal", "private draft")
    # Joining does not publish prior results. Start new work without
    # sending the private draft, then restore it before switching chats.
    view.write(CTRL_S)
    view.expect("Restore draft")
    view.submit("Check the new title.")
    view.expect("Title checked.", "READY")
    view.write(CTRL_S)
    view.expect("Title checked.", "private draft")
    view.write(CTRL_K + b"Other notebook\r")
    view.expect("Other notebook", "Other remark")
    screen = join(view, "Verify existing work", "beta")
    assert "alpha" in screen
    assert "private draft" not in screen and "Title checked." not in screen
    view.write(b"alpha\r")
    view.expect("Open chat")
    view.write(b"\r")
    screen = view.expect("Primary journal", "private draft", "First answer.")
    assert "Other remark" not in screen


def connect(view, board, token):
    command(view, "collab", "NeverD Collab server", "general")
    view.write(b"\r")
    view.expect("Enter Apply")
    origin = f"http://127.0.0.1:{board.server_port}"
    view.write(origin.encode() + b"\r")
    view.expect("NeverD Collab server", origin)
    view.write(F5)
    view.expect("Y Confirm", origin, "#general", "The token is not saved")
    assert not (board.reads if token == TOKEN else board.agent_reads)
    view.write(b"y")
    view.expect("Personal or agent token", "Enter Apply")
    view.write(token.encode())
    assert token[:8] not in view.expect("•" * 16, "Enter Apply")
    view.write(b"\r")
    return origin


def inbox(view, board):
    command(view, "collab", "NeverD Collab server")
    view.write(F5)
    view.expect("https://collab.example.org", "NeverD Collab server")
    view.write(ESC)
    view.expect("Primary journal", "private draft")
    origin = connect(view, board, TOKEN)
    screen = view.expect("#general", "Latest", "wren", "Mark as read")
    assert "Agent collaboration" not in screen
    # The first Enter should open the newest message, even when the only
    # available action while connecting was Disconnect.
    view.write(b"\r")
    view.expect("Plain text /new [report](file:///example)", "Enter Answer")
    view.write(ESC)
    view.expect("Latest", "wren")
    # The first keystroke after the conversation shortcut belongs to
    # the search, even if it is the confirmation key.
    view.write(b"write to this channel\r")
    view.expect("Enter New line")
    view.submit("Leave this unsent.", chat=False)
    view.expect("Y Confirm", origin, "Leave this unsent.")
    view.write(CTRL_K + b"y")
    view.expect("F6 Conversation menu", "Primary journal")
    view.write(ESC)
    view.expect("Primary journal", "private draft", "F4 Evidence")
    assert not board.rejected and not board.posts
    command(view, "collab", "Latest", "wren")
    view.write(b"write to this channel\r")
    view.expect("Enter New line")
    view.submit("Please revise", chat=False)
    view.expect("Y Confirm", "Please revise", origin)
    view.write(b"y")
    view.expect("The channel changed.", "Refresh")
    view.write(b"refresh\r")
    view.expect("Latest", "Restore draft")
    view.write(b"restore draft\r")
    view.expect("Enter New line", "Please revise")
    view.write(ESC)
    view.expect("Latest", "wren")
    assert board.rejected == [dict(body="Please revise", kind="message", reply_to=0)]
    view.write(b"wren\r")
    view.expect("Plain text /new [report](file:///example)", "Enter Answer")
    view.write(b"\r")
    view.expect("Answer", "Enter New line")
    view.submit("Reviewed answer", chat=False)
    view.expect("Y Confirm", "Reviewed answer", origin, "wren")
    view.write(ESC)
    view.expect("Reviewed answer", "Enter New line")
    assert not board.posts
    view.write(F5)
    view.expect("Y Confirm", "Reviewed answer")
    view.write(b"y")
    view.expect("No receipt", "Retry")
    assert len(board.posts) == 1
    view.write(b"retry\r")
    view.expect("Y Confirm", "No receipt", "Reviewed answer", origin)
    view.write(b"y")
    assert "Restore draft" not in view.expect("Reviewed answer", "Mark as read", "Latest")
    assert len(board.posts) == 2 and board.posts[0] == board.posts[1]
    key, body = board.posts[0]
    assert key and body == dict(body="Reviewed answer", kind="answer", reply_to=1)
    # Both labels below are already visible. Wait for the filtered selection
    # so a partial ConPTY redraw cannot satisfy the check after Enter.
    view.write(b"mark as read")
    view.expect("Filter  mark as read", "› Mark as read", "Enter Select")
    view.write(b"\r")
    assert "Mark as read" not in view.expect("Latest", "Reviewed answer")
    view.write(b"open questions\r")
    view.expect("No messages", "Latest")
    assert {"tasks": ["true"]} in board.reads
    view.write(b"disconnect\r")
    view.expect("Y Confirm", "Disconnect", origin)
    view.write(b"y")
    view.expect("Primary journal", "private draft", "First answer.")


def agent(view, board, server):
    connect(view, board, AGENT_TOKEN)
    view.expect("Agent collaboration", "Ask host")
    view.write(b"agent collaboration\r")
    view.expect("Enable for this chat")
    view.write(b"\r")
    screen = view.expect("Peer agent", "unlimited by default")
    assert "Local budget" not in screen and "Max USD per million tokens" not in screen
    view.write(b"\reditor\r")
    view.expect("Peer agent", "editor")
    view.write(b"set a local spending limit\r")
    view.expect("Local budget", "Max USD per million tokens")
    view.write(DOWN + b"\r1\r" + DOWN + b"\r2.5001\r" + F5)
    view.expect("Check the chat model, peer, limits and price.")
    view.write(b"\r\x152.5\r" + F5)
    view.expect("Y Confirm", "editor", "deepseek-flash", "Reserved per request: USD 0.16256")
    assert not any("peer" in query for query in board.agent_reads)
    view.write(b"y")
    view.expect("Listening for editor", "Divide work", "Stop local agent")
    assert len(server.requests) == 2
    view.write(b"divide work\r")
    view.expect("Shared goal", "Enter New line")
    view.submit("Pick a title", chat=False)
    view.expect("Divide work", "Y Confirm", "Pick a title")
    assert not board.tasks and len(server.requests) == 2
    view.write(b"y")
    view.expect("Listening for editor", "1 pending")
    assert board.tasks == [dict(dispatch="task", recipient="editor", body="Suggest a title.", reply_to=0)]
    assert len(server.requests) == 3
    request = server.requests[-1]
    assert not request.get("tools") and "Pick a title" in json.dumps(request)
    for private in ("private draft", "First question", "Other remark", "Title checked.",
                    "Plain text /new", TOKEN, AGENT_TOKEN):
        assert private not in json.dumps(request)
    view.write(b"stop local agent\r")
    view.expect("Agent collaboration is off.", "Enable for this chat")
    view.write(ESC)
    view.expect("Ask host", "Disconnect")
    view.write(ESC)
    view.expect("Primary journal", "private draft")


def exercise(tui, cli, root, server):
    task = json.dumps(dict(action="handoff", body="Suggest a title."))
    server.plan = [stream("First answer."), stream("Title checked."), stream(task)]
    server.requests, server.times = [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Peer fixture")
        project = ws.state["activeId"]
        main = ws.state["activeProject"]["sessionId"]
        assert ws.invoke("updateToolAccess", "full")
        ws.ask("First question")
        ws.invoke("renameSession", project, main, "", "Primary journal")
        ws.invoke("setDraft", "private draft")
        assert ws.invoke("createSession", project)
        second = ws.state["activeProject"]["sessionId"]
        ws.invoke("renameSession", project, second, "", "Other notebook")
        ws.invoke("setDraft", "Other remark")
        assert ws.invoke("selectSession", project, main)
    finally:
        ws.close()

    with ThreadingHTTPServer(("127.0.0.1", 0), Board) as board:
        board.reads, board.posts, board.rejected = [], [], []
        board.agent_reads, board.tasks = [], []
        worker = Thread(target=board.serve_forever, daemon=True)
        worker.start()
        try:
            with terminal(tui, root, columns=119, rows=37) as view:
                view.expect("Primary journal", "First answer.", "private draft")
                automatic(view)
                local_peers(view)
                inbox(view, board)
                cursor, = (root / "home" / "collab").glob("*.json")
                assert json.loads(cursor.read_bytes())["seen"] == 2
                agent(view, board, server)
                view.quit()
        finally:
            board.shutdown()
            worker.join()
    assert len(server.requests) == 3
    assert "private draft" not in json.dumps(server.requests)
    try:
        ws.open()
        assert ws.state["modelSettings"]["autoProtocol"] is True
        assert ws.state["activeProject"]["coordination"]["mode"] == "off"
        assert not ws.state["activeProject"].get("collaboration")
        assert ws.invoke("updateToolAccess", "read-only")
    finally:
        ws.close()
    with terminal(tui, root) as view:
        view.expect("Primary journal", "private draft")
        for name in (b"coordination", b"collab"):
            view.write(CTRL_P + b"/" + name)
            view.expect("No matches")
            view.write(ESC)
            view.expect("Primary journal", "private draft")
        view.quit()
    for base in (root / "home", root / "book"):
        for path in base.rglob("*"):
            if path.is_file():
                saved = path.read_bytes()
                assert TOKEN.encode() not in saved and AGENT_TOKEN.encode() not in saved, path


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
