#!/usr/bin/env python3
"""Continue a saved workspace chat and open its evidence through a real PTY."""

import argparse
from contextlib import contextmanager
import errno
import fcntl
from http.server import ThreadingHTTPServer
import os
from pathlib import Path
import pty
import re
import select
import struct
import signal
import subprocess
import sys
import tempfile
import termios
import threading
import time
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools/neverd-harness/tests"))
sys.path.insert(0, str(REPO / "scripts"))
from ChatReplay import Handler, Workspace, stream
from prepare_source_dialect_corpus import native_elf

F4, F5, F10 = b"\x1bOS", b"\x1b[15~", b"\x1b[21~"
CSI = re.compile(rb"\x1b\[[0-?]*[ -/]*[@-~]")


class Terminal:
    def __init__(self, master, process):
        self.master = master
        self.process = process
        self.output = b""
        self.paste_query = False

    def write(self, data):
        os.write(self.master, data)

    def resize(self, columns, rows=40):
        fcntl.ioctl(self.master, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))
        self.process.send_signal(signal.SIGWINCH)

    def expect(self, *texts):
        deadline = time.monotonic() + 25
        while time.monotonic() < deadline:
            screen = CSI.sub(b"", self.output).decode("utf-8", errors="replace")
            if all(text in screen for text in texts):
                self.output = b""
                return
            if not select.select([self.master], [], [], max(0, deadline - time.monotonic()))[0]:
                break
            try:
                data = os.read(self.master, 65536)
            except OSError as error:
                if error.errno != errno.EIO:
                    raise
                break
            if not data:
                break
            self.output += data
            if b"\x1b[?2004$p" in self.output:
                self.paste_query = True
        raise AssertionError(f"Expected {texts!r} in the terminal. Last output:\n{screen[-6000:]}")

    def submit(self, text):
        self.write(b"\x1b[200~" + text.encode() + b"\x1b[201~" + F5)

    def quit(self):
        self.write(F10)
        # Drain the last redraws so a full PTY buffer cannot block shutdown.
        deadline = time.monotonic() + 15
        while self.process.poll() is None and time.monotonic() < deadline:
            if select.select([self.master], [], [], 0.1)[0]:
                os.read(self.master, 65536)
        assert self.process.poll() == 0, "TUI did not close cleanly"


@contextmanager
def terminal(tui, root, columns=125, language="en", rows=40):
    master, slave = pty.openpty()
    try:
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))
        previous = termios.tcgetattr(slave)
        command = [tui, "--language", language, "--data-dir", root / "home", "--project", root / "book"]
        with subprocess.Popen(
            command, stdin=slave, stdout=slave, stderr=slave, cwd=root
        ) as process:
            try:
                yield Terminal(master, process)
            finally:
                if process.poll() is None:
                    process.kill()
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
        assert record.get("successful") and "mov" in record["text"], (record, workspace.notices)
        workspace.invoke("attachEvidence", record["id"], False)
        assert workspace.state["draftContext"][0]["evidenceId"] == record["id"]
        session_id = workspace.state["activeProject"]["sessionId"]
        assert session_id
        return session_id, record["id"]
    finally:
        workspace.close()


def exercise(tui, cli, root, server):
    noninteractive = subprocess.run(
        [tui, "--data-dir", root / "noninteractive"], stdin=subprocess.DEVNULL,
        capture_output=True, timeout=10,
    )
    assert noninteractive.returncode == 2 and b"interactive terminal" in noninteractive.stderr
    assert not (root / "noninteractive").exists()
    server.plan, server.requests, server.times = [stream("COPPER noted.")], [], []
    session_id, evidence_id = prepare(cli, server, root)
    # The picker must locate the structured attachment even when the model
    # does not echo an evidence URL in its answer.
    reply = "Record ready."
    server.plan.extend([stream(reply), stream("COPPER confirmed.")])
    question = "打开记录。\nShow the sample."
    followup = "Which prefix did we agree on?\nAnswer briefly."
    with terminal(tui, root) as view:
        view.expect("COPPER noted.")
        assert view.paste_query, "The TUI did not query bracketed-paste support"
        view.write(b"\x1b[?2004;1$y")
        view.expect("Enter Send/Queue")
        view.submit(question)
        view.expect("Record ready.")
        view.write(F4)
        view.expect("Open evidence by ID")
        view.write(b"\r")
        view.expect("mov", "Record ready.")
        view.write(b"a")
        view.expect("1 attached", "Read-only access")
        view.write(b"\x10remove a draft attachment\r")
        view.expect("Choose the attachment to remove", evidence_id)
        view.write(b"\r")
        view.expect("F4 Evidence")
        view.write(F4)
        view.expect("Open evidence by ID")
        view.write(b"\r")
        view.expect("mov")
        view.write(b"A")
        view.expect("1 attached")
        view.write(b"Which prefix did we agree on?\x0eAnswer briefly.\r")
        view.expect("COPPER confirmed.")
        view.quit()

    assert len(server.requests) == 3, len(server.requests)
    turns = "\n".join(
        row["content"] for row in server.requests[-1]["messages"] if row["role"] in ("user", "assistant")
    )
    assert all(text in turns for text in ("COPPER noted.", evidence_id, "Record ready.", followup))
    last_user = next(row for row in reversed(server.requests[-1]["messages"]) if row["role"] == "user")
    assert followup in last_user["content"] and evidence_id in last_user["content"]
    workspace = Workspace(cli, server, root)
    try:
        workspace.open()
        assert workspace.state["activeProject"]["sessionId"] == session_id
        assert [row["text"] for row in workspace.rows[-4:]] == [
            question, reply, followup, "COPPER confirmed."
        ]
        assert workspace.rows[-4]["context"][0]["evidenceId"] == evidence_id
        assert workspace.rows[-2]["context"][0]["evidenceId"] == evidence_id
        with terminal(tui, root, columns=68, language="zh-CN") as reopened:
            reopened.expect("[r] 重试")
            workspace.close()
            reopened.write(b"r\n")
            reopened.expect("COPPER confirmed.")
            reopened.write(F4)
            reopened.expect("按 ID 打开证据")
            reopened.write(b"\r")
            reopened.expect("mov", "sample.elf")
            # This PTY does not acknowledge bracketed paste. Normal Return
            # must edit the draft, so a pasted line cannot launch a model.
            reopened.write(b"\x1b")
            reopened.expect("F5 发送/排队")
            reopened.write(b"Saved\rline two.")
            reopened.expect("line two.")
            reopened.quit()
        workspace.open()
        assert workspace.state["draft"] == "Saved\nline two."
        assert len(server.requests) == 3, "Opening a conversation reissued a model request"
    finally:
        workspace.close()


def run_fixture(exercise_scenario, description):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("tui", type=lambda p: Path(p).resolve())
    parser.add_argument("cli", type=lambda p: Path(p).resolve())
    args = parser.parse_args()
    with (
        tempfile.TemporaryDirectory() as temp,
        ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server,
    ):
        root = Path(temp)
        env = dict(
            TERM="xterm-256color", XDG_CONFIG_HOME=str(root / "config"),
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
    run_fixture(exercise, __doc__)
