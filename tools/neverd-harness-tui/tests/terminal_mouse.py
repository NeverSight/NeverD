"""Use the rendered terminal cells to exercise opt-in SGR mouse navigation."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import CTRL_L, SAMPLE_INSTRUCTION, prepare, run_fixture, stream, terminal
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
    prepare(cli, server, root)
    with terminal(tui, root) as view:
        view.expect("COPPER noted.", "F4 Evidence")
        click(view, "F4 Evidence")
        view.write(b"unchanged")
        view.expect("unchanged", "F4 Evidence")
        view.quit()

    reply = "\n".join(f"Marker {i:02}" for i in range(48))
    server.plan.append(stream(reply))
    with terminal(tui, root, columns=112, rows=22, mouse=True) as view:
        view.expect("unchanged", "Send/Queue")
        send = point(view, "Send/Queue")
        other = point(view, "F4 Evidence")
        view.write(mouse(send) + mouse(other, 32) + mouse(send, release=True))
        view.write(b" draft")
        view.expect("unchanged draft", "Send/Queue")
        assert len(server.requests) == 1
        click(view, "Send/Queue")
        view.expect("Marker 47", "READY")
        view.write(b"Keep this text")
        view.expect("Keep this text", "Marker 47")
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
        view.expect("Draft attachments", "evidence")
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
    assert len(server.requests) == 2


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
