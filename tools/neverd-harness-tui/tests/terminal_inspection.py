"""Capture a synthetic function in the worker and reuse the saved record from the TUI."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F4, SAMPLE_INSTRUCTION, Workspace, native_elf, run_fixture, terminal
from terminal_workspace import command, ESC


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [], [], []
    ws = Workspace(cli, server, root)
    data, address = native_elf(False)
    try:
        ws.create({}, title="Worker fixture")
        assert ws.invoke("updateToolAccess", "chat-only")
        sample = ws.book / "sample.elf"
        sample.write_bytes(data)
        ws.invoke("addObject", str(sample))
        while not ws.state["activeProject"].get("objects"):
            ws.read()
        ws.invoke("setDraft", "Keep my draft")
    finally:
        ws.close()

    with terminal(tui, root) as view:
        view.expect("Keep my draft")
        command(view, "objects", "sample.elf", "Add analysis object")
        view.write(ESC)
        view.expect("Keep my draft")
        command(view, "inspect", "Function evidence", "sample.elf")
        view.write(b"\r" + hex(address).encode() + b"\r")
        view.expect("Pseudocode", "Disassembly", "Cross references", "Control flow")
        view.write(b"disassembly\r")
        view.expect(SAMPLE_INSTRUCTION, "Last page", "A Attach")
        view.write(b"\r")
        view.expect("Attach as reference", "Change review")
        view.write(b"attach as reference\r")
        view.expect("Keep my draft", "1 attached")
        view.quit()

    try:
        ws.open()
        assert ws.state["draft"] == "Keep my draft"
        assert ws.state["toolAccess"] == "chat-only"
        evidence = ws.state["draftContext"][0]["evidenceId"]
        assert evidence
    finally:
        ws.close()
    with terminal(tui, root) as view:
        view.expect("Keep my draft", "1 attached")
        view.write(F4 + b"open evidence by id\r" + evidence.encode() + b"\r")
        view.expect(SAMPLE_INSTRUCTION, evidence)
        view.write(ESC)
        view.expect("Keep my draft")
        view.quit()
    assert not server.requests, "Reading a local record should not call a model"


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
