"""Check visual Arabic on a cell terminal while retaining logical UTF-8 data."""

import os
from pathlib import Path
import re
import sys
import unicodedata
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import Workspace, run_fixture, stream, terminal

SHAPED = re.compile(r"[\ufe70-\ufefc]{2,}")


def exercise(tui, cli, root, server):
    question = "مساحة العمل"
    answer = "NeverD 42"
    server.plan, server.requests, server.times = [stream(answer)], [], []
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
            screen = view.expect(answer, ready)
            # NFKC removes the choice of contextual forms, preserving order.
            assert "لمعلا ةحاسم" in unicodedata.normalize("NFKC", screen), screen
            view.write(b"\x06" + question.encode() + b"\r")
            screen = view.expect("Ctrl-F", "Esc", answer)
            assert "لمعلا ةحاسم" in unicodedata.normalize("NFKC", screen)
            view.quit()
    assert len(server.requests) == 1
    assert question in server.requests[0]["messages"][-1]["content"]

    # The same transcript on a terminal with native BiDi uses logical order.
    with terminal(tui, root, language="ar") as view:
        screen = view.expect(question, answer, "أنت")
        assert not SHAPED.search(screen)
        view.quit()


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
