"""Check visual Arabic on a cell terminal while retaining logical UTF-8 data."""

import os
from pathlib import Path
import re
import sys
import unicodedata
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_mouse import mouse, point
from terminal_session import (
    F4, SAMPLE_INSTRUCTION, Workspace, prepare, run_fixture, stream, terminal,
)
from terminal_workspace import command

SHAPED = re.compile(r"[\ufe70-\ufefc]{2,}")


def check_meter(screen):
    # Keep the percentage in reading order and the speed next to its unit.
    row = next(line for line in screen.splitlines() if "TPS" in line)
    assert re.search(r"\d+%", row) and re.search(r"\d TPS\b", row), row


def exercise(tui, cli, root, server):
    question = "مساحة العمل"
    # Use a delayed reply so elapsed time and the output rate are nonzero.
    answer = "VISIBLE-042"
    server.plan, server.requests, server.times = ["heartbeats"], [], []
    workspace = Workspace(cli, server, root)
    try:
        workspace.create({})
        assert workspace.invoke("updateToolAccess", "chat-only")
    finally:
        workspace.close()

    with patch.dict(os.environ, TERM_PROGRAM="vscode", NEVERD_TUI_BIDI=""):
        with terminal(tui, root, language="ar") as view:
            start = view.expect("F5", SHAPED)
            # The state is the last word in the header regardless of its styling.
            ready = start.splitlines()[0].split()[-1]
            assert unicodedata.normalize("NFKC", ready) == "جاهز"[::-1], start
            view.submit(question)
            screen = view.expect(answer, ready, "TPS")
            check_meter(screen)
            # NFKC removes the choice of contextual forms, preserving order.
            assert "لمعلا ةحاسم" in unicodedata.normalize("NFKC", screen), screen
            view.write(b"\x06" + question.encode() + b"\r")
            screen = view.expect("Ctrl-F", "Esc", answer)
            assert "لمعلا ةحاسم" in unicodedata.normalize("NFKC", screen)
            view.quit()
        with terminal(tui, root, language="ar", mouse=True) as view:
            check_meter(view.expect(answer, ready, "TPS"))
            view.quit()
        # Drag over the first visual word. It is the second stored word.
        with terminal(tui, root, mouse=True) as view:
            view.expect(answer, SHAPED)
            command(view, "messages " + question, "Message actions", SHAPED)
            view.write(b"\rdetails\r")
            view.expect("F6 Select text", SHAPED)
            displayed = unicodedata.normalize("NFKC", view.screen.text())
            assert "لمعلا ةحاسم" in displayed, displayed
            # The session title can also contain the question.
            for y, row in enumerate(view.screen.cells, 1):
                if unicodedata.normalize("NFKC", "".join(row)).strip() == "لمعلا ةحاسم":
                    column = next(i for i, cell in enumerate(row, 1) if cell.strip())
                    break
            else:
                raise AssertionError(displayed)
            start, end = (column, y), (column + 4, y)
            view.write(mouse(start) + mouse(end, 32) + mouse(end, release=True))
            selected = view.expect("Enter Quote")
            assert "لمعلا ةحاسم" in unicodedata.normalize("NFKC", selected)
            view.write(b"\r")
            view.expect("Y Confirm", SHAPED)
            view.write(b"y")
            view.expect("1 attached")
            view.quit()
    try:
        workspace.open()
        selection = workspace.state["draftContext"][-1]
        assert selection["text"] == "العمل", selection
        assert selection["passage"]["start"] == len("مساحة "), selection
    finally:
        workspace.close()
    assert len(server.requests) == 1
    assert question in server.requests[0]["messages"][-1]["content"]

    # The same transcript on a terminal with native BiDi uses logical order.
    with terminal(tui, root, language="ar") as view:
        screen = view.expect(question, answer, "أنت", "TPS")
        check_meter(screen)
        assert not SHAPED.search(screen)
        view.quit()


def check_evidence(tui, cli, root, server):
    server.plan, server.requests, server.times = [
        stream("COPPER noted."), stream("Report ready."),
    ], [], []
    _, record = prepare(cli, server, root)
    label = "المراجعة"
    with patch.dict(os.environ, NEVERD_TUI_BIDI="visual"):
        with terminal(tui, root, columns=118, language="ar", mouse=True) as view:
            view.expect("COPPER noted.", "F4")
            view.submit("Describe the sample.")
            view.expect("Report ready.", "F4")
            view.write(F4)
            view.expect("sample.elf", record, "Enter")
            view.write(b"\r")
            screen = view.expect(record, "sample.elf", SAMPLE_INSTRUCTION, "F6")
            heading = next(line for line in screen.splitlines() if "sample.elf" in line)
            assert label[::-1] in unicodedata.normalize("NFKC", heading), heading
            # At 32 cells the revision must wrap, without splitting the word.
            view.resize(32)
            narrow = view.expect("sample.elf", SAMPLE_INSTRUCTION, absent=("Report ready.",))
            assert label[::-1] in unicodedata.normalize("NFKC", narrow), narrow
            view.resize(118)
            view.expect("Report ready.", record, SAMPLE_INSTRUCTION)
            view.write(b"\x06" + label.encode())
            found = view.expect("1/1", record)
            assert label[::-1] in unicodedata.normalize("NFKC", found), found
            view.write(b"\x1b")
            view.expect("F6", "Ctrl-F", record)
            # The leftmost three displayed letters are the final three in storage.
            word = next(w for w in heading.split()
                        if unicodedata.normalize("NFKC", w) == label[::-1])
            start = x, y = point(view, word)
            end = x + 2, y
            view.write(mouse(start) + mouse(end, 32) + mouse(end, release=True))
            view.expect("Ctrl-B", "Enter", "Space")
            view.write(b"\x19")
            view.expect("OSC 52", "Esc")
            view.check_copy(label[-3:], "Ctrl-B", "Enter")
            view.quit()
    with terminal(tui, root, language="ar") as view:
        view.expect("Report ready.", "F4")
        view.write(F4)
        view.expect("sample.elf", record, "Enter")
        view.write(b"\r")
        view.expect(label + " 1", record, SAMPLE_INSTRUCTION)
        view.quit()
    assert len(server.requests) == 2


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
    run_fixture(check_evidence, __doc__)
