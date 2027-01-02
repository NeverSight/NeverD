#!/usr/bin/env python3
"""Continue a saved chat through a native POSIX PTY or Windows ConPTY."""

import argparse
import base64
from contextlib import contextmanager
import errno
from http.server import ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
from socketserver import TCPServer
import subprocess
import sys
import tempfile
import threading
import time
from unittest.mock import patch

if os.name != "nt":
    import fcntl
    import pty
    import select
    import signal
    import struct
    import termios

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools/neverd-harness/tests"))
sys.path.insert(0, str(REPO / "scripts"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
from ChatReplay import Handler, Workspace, stream, tool_reply
from prepare_source_dialect_corpus import native_elf
from terminal_screen import TerminalScreen

F4, F5, F10 = b"\x1bOS", b"\x1b[15~", b"\x1b[21~"
# ConPTY confirms bracketed paste. The private POSIX PTY leaves the mode
# query unanswered until a test explicitly opts in.
DEFAULT_SEND_HINT = "Enter Send" if os.name == "nt" else "F5 Send"
CTRL_L = b"\x0c"
SAMPLE_INSTRUCTION = re.compile(r"\bmov\s+eax,\s*(?:0x0*7|7)\b", re.IGNORECASE)


class LoopbackServer(ThreadingHTTPServer):
    """Keep the test servers on a numeric address, independent of reverse DNS."""

    def __init__(self, handler):
        super().__init__(("127.0.0.1", 0), handler)

    def server_bind(self):
        # HTTPServer normally looks up a name. All our clients use the bound IP.
        TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address


class PosixPty:
    def __init__(self, master, process):
        self.master = master
        self.process = process

    def write(self, data):
        os.write(self.master, data)

    def resize(self, columns, rows):
        fcntl.ioctl(self.master, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))
        self.process.send_signal(signal.SIGWINCH)

    def read(self, timeout):
        if not select.select([self.master], [], [], timeout)[0]:
            return b""
        try:
            return os.read(self.master, 65536)
        except OSError as error:
            if error.errno != errno.EIO:
                raise
            return b""


class Terminal:
    def __init__(self, transport, columns, rows):
        self.transport = transport
        self.process = transport.process
        self.screen = TerminalScreen(columns, rows)

    @property
    def paste_query(self):
        return self.screen.paste_query

    @property
    def master(self):
        # Expose the actual POSIX PTY for the termios restoration test.
        return self.transport.master

    def write(self, data):
        self.transport.write(data)

    def resize(self, columns, rows=40):
        self.transport.resize(columns, rows)
        self.screen.resize(columns, rows)

    def expect(self, *texts, absent=()):
        """Wait for all required text and removals in the same visible frame."""
        deadline = time.monotonic() + 25
        while time.monotonic() < deadline:
            data = self.transport.read(max(0, deadline - time.monotonic()))
            if not data:
                break
            self.screen.feed(data)
            if self.screen.synchronized:
                continue
            screen = self.screen.text()
            if (all(text.search(screen) if isinstance(text, re.Pattern) else text in screen
                    for text in texts) and all(text not in screen for text in absent)):
                return screen
        missing = f" without {absent!r}" if absent else ""
        raise AssertionError(
            f"Expected {texts!r}{missing} in the terminal. Last screen:\n{self.screen.text()}"
        )

    def submit(self, text, *, chat=True):
        if os.name == "nt":
            # ConPTY negotiates VT mode itself. Ctrl-N inserts a newline
            # in chat, but opens a new file in the editor. Multiline fields
            # and files always use Enter for a newline and F5 to save.
            newline = b"\x0e" if chat else b"\r"
            self.write(text.encode().replace(b"\n", newline) + F5)
        else:
            self.write(b"\x1b[200~" + text.encode() + b"\x1b[201~" + F5)

    def check_copy(self, value, *returned):
        if os.name == "nt":
            # ConPTY owns host clipboard integration. Cancel the preview.
            self.write(b"\x1b")
            self.expect(*returned)
            return
        # Capture exactly one write on a private PTY. No host clipboard
        # access is needed and the sequence never reaches the outer shell.
        output = bytearray()
        read = self.transport.read

        def capture(timeout):
            data = read(timeout)
            output.extend(data)
            return data

        with patch.object(self.transport, "read", capture):
            self.write(b"y")
            self.expect("OSC 52", *returned)
        assert b"\x1b]52;c;" + base64.b64encode(value.encode()) + b"\x07" in output
        assert output.count(b"\x1b]52;") == 1

    def quit(self):
        self.write(F10)
        # Drain the last redraws so a full PTY buffer cannot block shutdown.
        deadline = time.monotonic() + 15
        while self.process.poll() is None and time.monotonic() < deadline:
            data = self.transport.read(0.1)
            if data:
                self.screen.feed(data)
        status = self.process.poll()
        assert status == 0, f"TUI did not close cleanly ({status}). Last screen:\n{self.screen.text()}"


@contextmanager
def terminal(tui, root, columns=125, language="en", rows=40, *, project="book", mouse=False):
    command = [tui, "--data-dir", root / "home"]
    if mouse:
        command.append("--mouse")
    if language is not None:
        command.extend(["--language", language])
    if project is not None:
        command.extend(["--project", root / project])
    if os.name == "nt":
        from windows_terminal import windows_terminal

        with windows_terminal(command, root, columns, rows) as transport:
            yield Terminal(transport, columns, rows)
        return

    master, slave = pty.openpty()
    try:
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))
        previous = termios.tcgetattr(slave)
        with subprocess.Popen(
            command, stdin=slave, stdout=slave, stderr=slave, cwd=root
        ) as process:
            try:
                yield Terminal(PosixPty(master, process), columns, rows)
            finally:
                if process.poll() is None:
                    process.kill()
            if sys.platform == "darwin":
                # Restoring ICANON sets PENDIN on Darwin. A readiness poll
                # lets the kernel process it without reading or flushing input.
                select.select([slave], [], [], 0)
            assert termios.tcgetattr(slave) == previous, "The TUI left its terminal in raw mode"
    finally:
        os.close(slave)
        os.close(master)


def prepare(cli, server, root):
    workspace = Workspace(cli, server, root)
    try:
        workspace.create({}, title="Terminal fixture")
        assert workspace.invoke("createSession", workspace.state["activeId"])
        assert workspace.invoke("updateToolAccess", "chat-only")
        assert workspace.ask("Remember that our prefix is COPPER.")["text"] == "COPPER noted."
        # The runtime itself fingerprints the object, captures evidence and
        # verifies the durable record. No test code writes the project schema.
        data, address = native_elf(False)
        target = workspace.book / "sample.elf"
        target.write_bytes(data)
        workspace.invoke("addObject", str(target))
        while not workspace.state["activeProject"].get("objects"):
            workspace.read()
        object_id = workspace.state["activeProject"]["objects"][0]["id"]
        workspace.invoke("inspectObject", object_id, hex(address), "disasm")
        while workspace.state["evidenceBusy"]:
            workspace.read()
        record = workspace.state["evidence"]
        assert record.get("successful") and SAMPLE_INSTRUCTION.search(record["text"]), (record, workspace.notices)
        workspace.invoke("attachEvidence", record["id"], False)
        assert workspace.state["draftContext"][0]["evidenceId"] == record["id"]
        session_id = workspace.state["activeProject"]["sessionId"]
        assert session_id
        return session_id, record["id"]
    finally:
        workspace.close()


def exercise(tui, cli, root, server):
    print("Loopback model ready. Checking non-interactive launch.", flush=True)
    noninteractive = subprocess.run(
        [tui, "--language", "en", "--data-dir", root / "noninteractive"], stdin=subprocess.DEVNULL,
        capture_output=True, timeout=10,
    )
    assert noninteractive.returncode == 2 and b"interactive terminal" in noninteractive.stderr
    assert not (root / "noninteractive").exists()
    print("Preparing a saved conversation and worker evidence.", flush=True)
    server.plan, server.requests, server.times = [stream("COPPER noted.")], [], []
    session_id, evidence_id = prepare(cli, server, root)
    # The picker must locate the structured attachment even when the model
    # does not echo an evidence URL in its answer.
    reply = "Record ready."
    answer = "COPPER confirmed. The recorded instruction is mov eax, 7."
    evidence_call = "read-attached-record"
    result = {
        "answer": answer,
        "findings": [{"claim": "The recorded instruction is mov eax, 7.", "evidence_ids": [evidence_id]}],
        "unresolved": [],
    }
    server.plan.extend([
        stream(reply),
        tool_reply((evidence_call, "read_evidence", {"evidence_id": evidence_id})),
        tool_reply(("finish-with-source", "submit_result", {"result": result})),
    ])
    question = "打开记录📎。\nShow the sample."
    followup = "Which prefix did we agree on?\nUse read_evidence on the attachment and quote one instruction."
    native = {"darwin": "macOS PTY", "win32": "Windows ConPTY"}.get(sys.platform, "Linux PTY")
    print(f"{native} started with {tui.name}, {cli.name} and a loopback fixture model.", flush=True)
    with terminal(tui, root) as view:
        view.expect("COPPER noted.")
        print(f"Restored prior assistant reply from saved session {session_id}.", flush=True)
        if os.name != "nt":
            assert view.paste_query, "The TUI did not query bracketed-paste support"
            view.write(b"\x1b[?2004;1$y")
            view.expect("Enter Send")
        view.submit(question)
        view.expect(reply, "READY")
        resumed_messages = server.requests[1]["messages"]
        assert any(row["role"] == "user" and "Remember that our prefix is COPPER." in row["content"]
                   for row in resumed_messages), resumed_messages
        assert any(row["role"] == "assistant" and "COPPER noted." in row["content"]
                   for row in resumed_messages), resumed_messages
        assert resumed_messages[-1]["role"] == "user" and question in resumed_messages[-1]["content"]
        view.write(F4)
        view.expect("Open evidence by ID")
        view.write(b"\r")
        if os.name == "nt":
            view.expect(SAMPLE_INSTRUCTION)
        else:
            view.expect(SAMPLE_INSTRUCTION, reply)
        print(f"F4 displayed worker disassembly from evidence {evidence_id}.", flush=True)
        view.write(b"a")
        view.expect("1 attached", "Read-only access")
        view.write(b"\x10remove a draft attachment\r")
        view.expect("Choose the attachment to remove", evidence_id)
        view.write(b"\r")
        view.expect("F4 Evidence")
        view.write(F4)
        view.expect("Open evidence by ID")
        view.write(b"\r")
        view.expect(SAMPLE_INSTRUCTION)
        view.write(b"A")
        view.expect("1 attached")
        view.write(b"\x10tool access for all chats\r")
        view.expect("Read only")
        view.write(b"read only\r")
        view.expect("read-only")
        # Switch immediately, before the draft's delayed save. The selected
        # evidence and first line must stay with this same conversation.
        first_line, second_line = followup.split("\n")
        view.write(first_line.encode() + CTRL_L + b"ja\r")
        view.expect(first_line, "添付 1 件", "準備完了")
        assert len(server.requests) == 2, "Changing language submitted a draft"
        submit = F5 if os.name == "nt" else b"\r"
        view.write(b"\x0e" + second_line.encode() + submit)
        # The text can arrive before the runtime finishes saving this turn.
        # F10 intentionally asks for confirmation while work is still active.
        view.expect(answer, "準備完了")
        view.quit()

    assert len(server.requests) == 4, len(server.requests)
    followup_messages = server.requests[2]["messages"]
    assert "Japanese" in followup_messages[0]["content"]
    turns = "\n".join(
        row["content"] for row in followup_messages if row["role"] in ("user", "assistant")
    )
    assert all(text in turns for text in ("Remember that our prefix is COPPER.", "COPPER noted.",
                                         question, evidence_id, reply, followup))
    last_user = next(row for row in reversed(followup_messages) if row["role"] == "user")
    assert followup in last_user["content"] and evidence_id in last_user["content"]
    tool_outputs = [row["content"] for row in server.requests[3]["messages"]
                    if row["role"] == "tool" and row.get("tool_call_id") == evidence_call]
    assert len(tool_outputs) == 1, tool_outputs
    page = json.loads(tool_outputs[0])
    assert page["id"] == evidence_id and page["successful"] and page["complete"], page
    assert SAMPLE_INSTRUCTION.search(page["text"]), page
    print("Follow-up included the prior reply and attached evidence ID. The model requested read_evidence "
          "and received mov eax, 7 before submitting its cited answer.", flush=True)
    workspace = Workspace(cli, server, root)
    try:
        workspace.open()
        assert workspace.state["activeProject"]["sessionId"] == session_id
        assert [row["text"] for row in workspace.rows[-4:-1]] == [question, reply, followup]
        final = workspace.rows[-1]
        assert final["role"] == "assistant" and final["status"] == "succeeded", final
        assert answer in final["text"] and f"nd-evidence://{evidence_id}" in final["text"], final
        trace = workspace.invoke("execution", final["runId"])
        assert any(row["name"] == "read_evidence" and row["state"] == "succeeded"
                   and row["arguments"]["evidence_id"] == evidence_id for row in trace), trace
        assert any(row["name"] == "submit_result" and row["state"] == "succeeded" for row in trace), trace
        assert workspace.rows[-4]["context"][0]["evidenceId"] == evidence_id
        assert workspace.rows[-2]["context"][0]["evidenceId"] == evidence_id
        title = "Review 4.2"
        assert workspace.invoke("renameSession", workspace.state["activeId"], session_id, "", title)
        with terminal(tui, root, columns=68, language="zh-CN") as reopened:
            reopened.expect("[r] 重试")
            workspace.close()
            reopened.write(b"r\r")
            screen = reopened.expect("COPPER confirmed.", "[1]")
            assert "nd-evidence://" not in screen, screen
            reopened.write(F4)
            reopened.expect("按 ID 打开证据", "[1]")
            reopened.write(b"\r")
            reopened.expect(SAMPLE_INSTRUCTION, "sample.elf", evidence_id)
            # The label uses wide cells. Keep it with its number even when
            # the evidence ID below it has to wrap across two rows.
            reopened.resize(32)
            narrow = reopened.expect(SAMPLE_INSTRUCTION, "sample.elf", "修订版 1", title,
                                     absent=(evidence_id,))
            assert title in narrow.splitlines()[0]
            reopened.resize(68)
            wide = reopened.expect(SAMPLE_INSTRUCTION, "修订版 1", evidence_id, title)
            assert "Terminal fixture  /  " + title in wide.splitlines()[0]
            print("The active chat title stayed visible in evidence at 32 columns.", flush=True)
            print("The revision label stayed intact at 32 columns and the same evidence ID returned at 68.",
                  flush=True)
            reopened.write(b"\x1b")
            if os.name == "nt":
                reopened.expect("Ctrl-P")
                reopened.write(b"Saved\x0eline two.")
            else:
                # This POSIX PTY withheld DECRQM. Return must edit the draft.
                reopened.expect("F5 发送")
                reopened.write(b"Saved\rline two.")
            reopened.expect("line two.")
            reopened.quit()
        workspace.open()
        assert workspace.state["draft"] == "Saved\nline two."
        assert len(server.requests) == 4, "Opening a conversation reissued a model request"
        print("Reopened the same session with both replies, evidence references and unsent draft intact.",
              flush=True)
    finally:
        workspace.close()

    # A new profile has no model settings. Reading an existing session and
    # attaching its evidence must still work without submitting the draft.
    other = root / "unconfigured"
    other.mkdir()
    with terminal(tui, other, project=root / "book") as reopened:
        reopened.expect("COPPER confirmed.", "line two.", "F9", "API URL")
        reopened.write(b"\x10/map [1]\r")
        reopened.expect("Conversation map", "[1]", evidence_id)
        reopened.write(b"\r")
        reopened.expect(SAMPLE_INSTRUCTION)
        reopened.write(b"\x1b")
        reopened.expect("Esc Latest", "line two.")
        reopened.write(b"\x1b")
        reopened.expect("COPPER confirmed.", "line two.", absent=("Esc Latest",))
        print("Conversation map opened the saved citation and returned to its line.", flush=True)
        for rapid in (False, True):
            if rapid:
                reopened.write(b"\x10remove a draft attachment\r")
                reopened.expect("Choose the attachment to remove", evidence_id)
                reopened.write(b"\r")
                reopened.expect("line two.", "F9", absent=("1 attached",))
            reopened.write(F4)
            reopened.expect("Open evidence by ID")
            reopened.write(b"\r")
            reopened.expect(SAMPLE_INSTRUCTION)
            if rapid:
                # Open setup before the CLI's attachment notice is delivered.
                reopened.write(b"a" + F5)
            else:
                reopened.write(b"a")
                reopened.expect("1 attached", "line two.", "F9")
                reopened.write(F5)
            reopened.expect("Model provider", "Draft kept")
            reopened.resize(28, 8)
            reopened.expect("Draft kept. Not sent.", "API URL", "Model ID", "F5", "Esc")
            reopened.resize(125)
            reopened.expect("Model provider", "Draft kept. Save your settings, then send when ready.")
            reopened.write(b"\x1b")
            reopened.expect("1 attached", "line two.", "F9", "API URL")
        print("Provider setup kept the draft notice intact at 28 columns and restored it at 125.",
              flush=True)
        print("Attaching and pressing F5 together kept the same notice and draft.", flush=True)
        # This profile has history and a draft, but no matching usage snapshot.
        reopened.write(b"\x10/preview\r")
        reopened.expect("Next message context", "Measured after the first request",
                        "Draft attachments", "Context timeline")
        reopened.write(b"\r")
        report = reopened.expect("Context · Not measured yet", "Verified outputs", "Earlier request")
        assert "Next input estimate" not in report and "Compactions:" not in report, report
        reopened.write(b"\x1b")
        reopened.expect("Draft attachments", "Context timeline")
        reopened.write(b"\x1b[B\r")
        summary = reopened.expect("Draft attachments", evidence_id, "Enter Evidence", "R JSON")
        assert "Read this captured evidence" not in summary and 'ID  ' + evidence_id in summary, summary
        reopened.write(b"r")
        reopened.expect('"evidenceId"', evidence_id, '"objectId"', '"sha256"', '"text"', "R Details")
        reopened.write(b"R")
        reopened.expect("Draft attachments", evidence_id, "Enter Evidence", absent=('"evidenceId"',))
        print("Reference details kept the evidence ID and separated its JSON from the draft.", flush=True)
        reopened.write(b"\r")
        reopened.expect(SAMPLE_INSTRUCTION, evidence_id, "Esc Back", absent=("A Attach",))
        # The page and its options must not offer a second copy of this reference.
        reopened.write(b"a\r")
        reopened.expect("Function evidence", "Change review", absent=("Attach as reference",))
        reopened.write(b"\x1b")
        reopened.expect(SAMPLE_INSTRUCTION, evidence_id, "Esc Back", absent=("A Attach",))
        reopened.write(b"\x1b")
        reopened.expect("Draft attachments", evidence_id, "Enter Evidence")
        reopened.write(b"\x1b")
        reopened.expect("Context timeline", "Draft attachments", absent=(evidence_id,))
        # Escape returned to the same row. Enter should reopen its evidence.
        reopened.write(b"\r")
        reopened.expect("Draft attachments", evidence_id)
        reopened.write(b"\x1b")
        reopened.expect("Context timeline", "Draft attachments")
        reopened.write(b"\x1b")
        reopened.expect("1 attached", "line two.", "F9", "API URL")
        print("Context preview reopened the same evidence without inventing token counts.", flush=True)
        reopened.quit()
    workspace = Workspace(cli, server, other)
    try:
        workspace.open()
        assert workspace.state["activeProject"]["sessionId"] == session_id
        assert workspace.state["draft"] == "Saved\nline two."
        assert [row["evidenceId"] for row in workspace.state["draftContext"]] == [evidence_id]
        assert len(server.requests) == 4
        print("Opened the attached evidence from the preview and returned to the same draft "
              "without duplicating it.", flush=True)
    finally:
        workspace.close()
    print("Unconfigured profile reopened evidence and kept the unsent draft at provider setup.", flush=True)


def run_fixture(exercise_scenario, description):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("tui", type=lambda p: Path(p).resolve())
    parser.add_argument("cli", type=lambda p: Path(p).resolve())
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temp, LoopbackServer(Handler) as server:
        root = Path(temp)
        home = root / "user"
        home.mkdir()
        origin = f"http://127.0.0.1:{server.server_port}"
        env = dict(
            HOME=str(home), USERPROFILE=str(home),
            APPDATA=str(home / "Roaming"), LOCALAPPDATA=str(home / "Local"),
            NEVERD_UPDATE_CACHE_DIR=str(root / "updates"),
            NEVERD_UPDATE_MANIFEST_URL=origin + "/update-manifest.json",
            NEVERD_UPDATE_RELEASES_API_URL=origin + "/releases",
            TERM="xterm-256color", XDG_CONFIG_HOME=str(root / "config"),
            NEVERD_TUI_BIDI="logical",
            XDG_DATA_HOME=str(root / "xdg-data"),
            PATH=os.pathsep.join((str(args.cli.parent), os.environ["PATH"])),
        )
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            with patch.dict(os.environ, env):
                exercise_scenario(args.tui, args.cli, root, server)
        finally:
            server.shutdown()
            worker.join()


if __name__ == "__main__":
    print("Starting the loopback model.", flush=True)
    run_fixture(exercise, __doc__)
