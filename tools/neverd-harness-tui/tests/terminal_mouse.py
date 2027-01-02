"""Use the rendered terminal cells to exercise opt-in SGR mouse navigation."""

import os
from pathlib import Path
import sys
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import (
    CTRL_L, SAMPLE_INSTRUCTION, Workspace, native_elf, prepare, run_fixture, stream, terminal,
)
from terminal_workspace import CTRL_P, ESC


def point(view, label):
    # Double-width characters occupy two cells even though the continuation
    # cell contributes no code point to the text returned by the emulator.
    for y, row in enumerate(view.screen.cells, 1):
        start = "".join(row).find(label)
        if start < 0:
            continue
        for x, cell in enumerate(row, 1):
            if cell and start == 0:
                return x, y
            start -= len(cell)
    raise AssertionError(f"{label!r} is missing\n{view.screen.text()}")


def mouse(cell, button=0, *, release=False):
    x, y = cell
    return f"\x1b[<{button};{x};{y}{'m' if release else 'M'}".encode()


def click(view, label):
    cell = point(view, label)
    view.write(mouse(cell) + mouse(cell, release=True))


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [stream("COPPER noted.")], [], []
    # A compact caption must still activate its full workspace action.
    fresh = root / "welcome"
    fresh.mkdir()
    with terminal(tui, fresh, columns=28, rows=8, project=None, mouse=True) as view:
        view.expect("Open project…", "New project", "Model provider", "Ctrl-L",
                    "Enter Select", "F10 Quit")
        click(view, "Model provider")
        view.expect("Protocol", "API URL", "Model ID", "API key", "F5", "Esc")
        view.quit()
    _, evidence = prepare(cli, server, root)
    ws = Workspace(cli, server, root)
    try:
        ws.open()
        obj = ws.state["activeProject"]["objects"][0]["id"]
        _, address = native_elf(False)
        ws.invoke("inspectObject", obj, hex(address), "xrefs")
        while ws.state["evidenceBusy"]:
            ws.read()
        record = ws.state["evidence"]
        assert record["successful"] and record["id"] != evidence
        references = record["id"]
    finally:
        ws.close()

    with terminal(tui, root) as view:
        view.expect("COPPER noted.", "F4 Evidence")
        click(view, "F4 Evidence")
        view.write(b"unchanged")
        view.expect("unchanged", "F4 Evidence")
        view.quit()

    reply = "\n".join(f"Marker {i:02}" for i in range(48))
    reply += "\n" + "word " * 20 + "instruction."
    # An initial right-to-left mark occupies bytes but has no display cell.
    reply += f"\n\u200fهنا [3](nd-evidence://{evidence}) ثم [4](nd-evidence://{references})  الآن"
    reply += f"\n依据 [1](nd-evidence://{evidence}) and [12](nd-evidence://{evidence})."
    server.plan.append(stream(reply))
    with terminal(tui, root, columns=112, rows=22, mouse=True) as view:
        view.expect("unchanged", "Send")
        send = point(view, "Send")
        other = point(view, "F4 Evidence")
        view.write(mouse(send) + mouse(other, 32) + mouse(send, release=True))
        view.write(b" draft")
        view.expect("unchanged draft", "Send")
        assert len(server.requests) == 1
        click(view, "Send")
        screen = view.expect("Marker 47", "READY")
        assert "依据 [1] and [12]." in screen and "nd-evidence://" not in screen, screen
        assert "instruction." in screen and "\ufffd" not in screen, screen
        view.write(b"Keep this text")
        view.expect("Keep this text", "Marker 47", "Ctrl-T Conversation map")
        click(view, "Ctrl-T Conversation map")
        view.expect("Conversation map", "unchanged draft", "[12]", "Enter", absent=("F4 Evidence",))
        click(view, "Esc")
        view.expect("Keep this text", "Marker 47", "F4 Evidence")
        # A drag to a different reference must not open either one.
        view.write(mouse(point(view, "[1]")) + mouse(point(view, "[12]"), release=True))
        view.write(b"!")
        view.expect("Keep this text!", "[12]")
        click(view, "[12]")
        view.expect(SAMPLE_INSTRUCTION, evidence, "A Attach")
        view.write(ESC)
        view.expect("Keep this text", "[12]", "F4 Evidence")
        status_row = point(view, "chat-only")[1]
        view.write(mouse((8, 5), 64) * 22)
        view.expect("COPPER noted.", "Keep this text")
        view.write(mouse((8, 5), 65) * 22)
        view.expect("Marker 47", "Keep this text")
        click(view, "F4 Evidence")
        view.expect("Open evidence by ID", "Enter")
        click(view, "Enter")
        view.expect(SAMPLE_INSTRUCTION, "A Attach")
        click(view, "A Attach")
        view.expect("1 attached", "Keep this text", "Evidence reference added.")
        # A delayed notice should never move the status under the pointer.
        assert point(view, "1 attached")[1] == status_row

        click(view, "1 attached")
        view.expect("Draft attachments", evidence, "Enter Evidence", "R JSON")
        click(view, "R JSON")
        view.expect('"evidenceId"', evidence, "R Details", "Esc Back")
        click(view, "Esc Back")
        view.expect("Draft attachments", evidence, "Enter Evidence", absent=('"evidenceId"',))
        click(view, "Enter Evidence")
        view.expect(SAMPLE_INSTRUCTION, evidence, "Esc Back", absent=("A Attach",))
        click(view, "Esc Back")
        view.expect("Draft attachments", evidence, "Enter Evidence")
        click(view, "Esc")
        view.expect("1 attached", "Context")
        click(view, "Context")
        view.expect("Next message context")
        view.write(ESC)
        view.expect("chat-only", "Keep this text")
        click(view, "chat-only")
        view.expect("Tool access", "Read only")
        view.write(ESC)
        view.expect("Read-only access", "Keep this text")
        # Both the access hint and the shortcut bar advertise Ctrl-P.
        click(view, "Read-only access")
        view.expect("Quick access", "Research")
        click(view, "Esc")
        view.expect("Ctrl-P Commands", "Keep this text")
        click(view, "Ctrl-P Commands")
        view.expect("Quick access", "Research")
        click(view, "Research")
        view.expect("/memory")
        click(view, "Esc")
        view.expect("Keep this text")
        view.resize(42, 16)
        view.write(CTRL_P)
        view.expect("Quick access", "1/7")
        click(view, "‹")
        view.expect("All", "7/7")
        click(view, "›")
        view.expect("Quick access", "1/7")
        view.write(ESC)
        view.expect("Keep this text")
        view.resize(112, 24)
        view.write(CTRL_L + b"zh-CN")
        view.expect("简体中文")
        click(view, "简体中文")
        view.expect("Keep this text", "F4 证据")
        click(view, "命令")
        view.expect("Esc 返回")
        click(view, "返回")
        view.expect("Keep this text", "F4 证据")
        view.quit()
    # On a visual-order terminal FriBidi reverses the order of these two
    # references. The hit area must follow each displayed label.
    with patch.dict(os.environ, NEVERD_TUI_BIDI="visual"):
        with terminal(tui, root, mouse=True) as view:
            text = view.expect("Keep this text!", "[3]", "[4]")
            assert "\ufffd" not in text, text
            click(view, "[3]")
            view.expect(SAMPLE_INSTRUCTION, evidence, "A Attach")
            view.write(ESC)
            view.expect("Keep this text!", "[4]")
            click(view, "[4]")
            view.expect("Incoming references", references, "A Attach")
            click(view, "A Attach")
            view.expect("Keep this text!", "2 attached")
            click(view, "2 attached")
            view.expect("Draft attachments", evidence, references)
            click(view, references)
            view.expect("Incoming references", references, "Esc Back", absent=("A Attach",))
            view.write(b"r")
            view.expect('"columns"', references, "Esc Back")
            click(view, "Esc Back")
            view.expect("Draft attachments", evidence, references)
            # Enter here should use the same row that the mouse opened.
            view.write(b"\r")
            view.expect("Incoming references", references, "Esc Back")
            view.write(ESC)
            view.expect("Draft attachments", evidence, references)
            click(view, evidence)
            view.expect(SAMPLE_INSTRUCTION, evidence, "Esc Back")
            view.write(ESC)
            view.expect("Draft attachments", evidence, references)
            view.write(ESC)
            view.expect("Keep this text!", "2 attached")
            view.quit()
    assert len(server.requests) == 2


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
