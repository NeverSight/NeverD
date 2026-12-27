"""Recover uncited tool evidence from an earlier turn in a long conversation."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F4, Workspace, run_fixture, native_elf, stream, terminal
from ChatReplay import tool_reply


def exercise(tui, cli, root, server):
    session = Workspace(cli, server, root)
    try:
        session.create({})
        session.invoke("updateToolAccess", "read-only")
        data, address = native_elf(False)
        path = session.book / "sample.elf"
        path.write_bytes(data)
        session.invoke("addObject", str(path))
        while not session.state["activeProject"].get("objects"):
            session.read()
        obj = session.state["activeProject"]["objects"][0]["id"]
        # A later provider error leaves a successful tool record with no
        # citation or attachment in either public message.
        excerpt = "\n".join(f"Passage {i:03d} " + "sample text " * 7 for i in range(1, 121))
        server.plan = [
            tool_reply(("sample", "read_decompilation", {"object_id": obj, "address": hex(address)})),
            (400, "interrupted_after_read"), stream(excerpt), stream("Source received."),
        ]
        server.requests, server.times = [], []
        session.invoke("setDraft", "Read the sample function")
        assert session.invoke("sendRequest", obj)
        session.idle()
        first = session.rows[-1]
        assert first["status"] == "failed", first
        record = next(row for row in session.invoke("execution", first["runId"]) if row.get("evidenceId"))
        evidence_id = record["evidenceId"]
        assert evidence_id not in first["text"]
        server.plan[-1] = stream(f"Source received. [1](nd-evidence://{evidence_id})")
        session.invoke("updateToolAccess", "chat-only")
        assert session.ask("Give me the passage list")["text"].startswith("Passage 001")
    finally:
        session.close()

    with terminal(tui, root) as view:
        view.expect("Passage 120")
        view.write(b"\x1b[5~")
        view.expect("Passage 065")
        view.resize(64)
        view.expect("Passage 065")
        view.resize(125)
        view.expect("Passage 065")
        view.write(F4)
        view.expect("Evidence from an earlier reply")
        view.write(b"earlier reply\r")
        view.expect("Read the sample function", "Give me the passage list")
        view.write(b"read the sample\r")
        view.expect(evidence_id, "read_decompilation")
        view.write(b"\r")
        # The split view anchors the same passage and shows the real worker record.
        view.expect("Passage 065", evidence_id, "sample.elf")
        view.write(b"A")
        view.expect("1 attached", "Passage 065")
        # Jump to the original question, then open this turn directly. Its
        # tool evidence was never cited in the public reply.
        view.write(b"\x06sample function")
        view.expect("1 match", "sample function")
        view.write(b"\r")
        view.expect("Read the sample function", "F4 Evidence for this turn")
        view.write(F4)
        view.expect("Evidence from this reply", evidence_id, "read_decompilation")
        view.write(b"\x1b")
        view.expect("F4 Evidence for this turn", "1 attached")
        view.submit("What does the attached sample show?")
        screen = view.expect("Source received.", "READY")
        assert "Source received. [1]" in screen and "nd-evidence://" not in screen, screen
        # Search operates on the original Markdown and reveals the full ID.
        view.write(b"\x06" + evidence_id.encode())
        view.expect("1 match", evidence_id, "NeverD")
        view.write(b"\r")
        view.expect("nd-evidence://", evidence_id, "Esc Latest")
        view.write(b"\x1b")
        # An in-flight redraw of the match also contains "[1]" and
        # "F4 Evidence for this turn". Wait for the normal chat shortcuts.
        compact = view.expect("Source received. [1]", "F4 Evidence", "Ctrl-P Commands")
        assert "nd-evidence://" not in compact, compact
        view.write(F4)
        view.expect("[1] · sample.elf", evidence_id)
        view.quit()
    assert len(server.requests) == 4
    last = next(m for m in reversed(server.requests[-1]["messages"]) if m["role"] == "user")
    assert evidence_id in last["content"] and "attached sample" in last["content"]


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
