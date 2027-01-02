"""Keep the selected passage, a private follow-up and the main draft independent."""

import json
import os
from pathlib import Path
import signal
import subprocess
import sys
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import CTRL_L, F5, F10, Workspace, run_fixture, stream, terminal
from terminal_revisions import menu
from terminal_syntax import capture, colored, highlighted
from terminal_workspace import ESC, command
from ChatReplay import TAIL

CTRL_F, F6, F7, F9 = b"\x06", b"\x1b[17~", b"\x1b[18~", b"\x1b[20~"


def select(view, text):
    command(view, "messages round", "Message actions", "Round down.", "F6 Details")
    # Start searching before the first details frame has been drawn.
    view.write(F6 + CTRL_F + text.encode())
    search = view.expect("Find  " + text, "F6 Select text", "Second example.")
    assert any("Find  " + text in line and line.rstrip().endswith("1/1")
               for line in search.splitlines()), search
    view.write(ESC)
    view.expect("F6 Select text", "Round down.", "Second example.", absent=("Find  " + text,))
    view.write(ESC)
    view.expect("Message actions", "Filter  round", "F6 Details")
    view.write(F6)
    view.expect("F6 Select text", "Round down.")
    view.write(CTRL_F + text.encode())
    view.expect("1/1", "F6 Select text")
    view.write(F6)
    view.expect("F5 Ask separately", "Enter Quote")
    view.write(F5)


def check_request(request, expected):
    assert not request.get("tools") and "previous_response_id" not in request
    text = json.dumps(request, ensure_ascii=False)
    for private in ("Private prefix", "Private suffix", "Main question", "Main draft", "Second example."):
        assert private not in text, private
    messages = request["messages"]
    assert [json.loads(row["content"]) for row in messages if row["role"] == "user"] == expected


def exercise(tui, cli, root, server):
    prefix = "Private prefix 界 📝\n"
    question = "Why here? Show the last rounding step."
    source = prefix + "Round down.\nSecond example.\nPrivate suffix"
    server.plan = [stream(source), stream("Private follow-up answer."), "hold_text"]
    server.requests, server.times = [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Passages")
        assert ws.invoke("updateToolAccess", "chat-only")
        message = ws.ask("Main question")
        ws.invoke("setDraft", "Main draft")
    finally:
        ws.close()
    with terminal(tui, root, columns=108, rows=27) as view:
        view.expect("Main draft", "Round down.")
        select(view, "Round down.")
        editor = view.expect("Ask about this passage", "No tools.", "Round down.", "F5 Send", "Enter New line")
        assert "Private prefix" not in editor and "Second example." not in editor
        view.write(b"\x1bOP")
        view.expect("Keyboard", "Follow-ups", "F5 Send", "Enter New line", "Esc Save")
        view.write(ESC)
        view.expect("Ask about this passage", "F5 Send")
        # Escape before the debounce fires. Reopening must restore this exact
        # selection and leave the original conversation draft untouched.
        # A standalone Escape is sent as a key, not an unfinished VT prefix.
        view.write(question.encode())
        view.write(ESC)
        view.expect("Main draft", "F4 Evidence")
        view.quit()
    assert len(server.requests) == 1
    lookup = {"messageId": message["id"], "version": 1}
    try:
        ws.open()
        assert ws.state["draft"] == "Main draft" and len(ws.rows) == 2
        thread = ws.invoke("passageThread", {"action": "open", "anchor": lookup})
        anchor = thread["anchor"]
        assert anchor["text"] == "Round down." and thread["draft"] == question
        assert anchor["start"] == len(prefix.encode("utf-16-le")) // 2
        assert anchor["prefix"].endswith("界 📝\n") and anchor["suffix"].startswith("\nSecond")
    finally:
        ws.close()

    with terminal(tui, root, columns=102, rows=26) as view:
        view.expect("Main draft", "Round down.")
        select(view, "Second example.")
        view.expect("Use this selection", "Round down.", "Second example.", "Why here?")
        view.write(ESC)
        original = view.expect("Follow-ups", "Why here?", "Round down.")
        assert "Second example." not in original
        view.write(b"\r")
        view.expect("F5 Send", "Why here?")
        view.write(F5)
        view.expect("Private follow-up answer.", "F6 Message actions")
        # A smaller terminal should still show the latest answer. Scrolling
        # back to the quote opts out of following the bottom on resize.
        view.resize(32, 12)
        view.expect("Private follow-up answer.", "F6", "Esc")
        view.write(b"\x1b[5~")
        view.expect("Round down.", "Why here?", absent=("Private follow-up answer.",))
        view.resize(44, 12)
        view.expect("Round down.", "Why here?")
        view.resize(102, 26)
        view.expect("Private follow-up answer.", "F6 Message actions")
        assert len(server.requests) == 2
        first = {"quote": "Round down.", "question": question}
        check_request(server.requests[1], [first])
        view.write(b"\r")
        view.expect("Ask about this passage", "F5 Send")
        view.submit("More detail", chat=False)
        view.expect("F7 Stop follow-up", TAIL)
        # Leaving the reader keeps its request alive. Quitting the workspace
        # must acknowledge that work before it can cancel the request.
        view.write(ESC)
        view.expect("Main draft", "F4 Evidence", absent=(TAIL,))
        view.write(F10)
        view.expect("Quit and stop active work?")
        view.write(ESC)
        view.expect("Main draft", "F4 Evidence")
        command(view, "map follow-ups", "Follow-ups: 1")
        view.write(b"\r")
        view.expect("F7 Stop follow-up", TAIL)
        view.write(CTRL_F + b"Why here")
        view.expect("1/1", "Why here")
        view.write(F7)
        view.expect("Draft", "More detail", "F6 Message actions", absent=(TAIL,))
        check_request(server.requests[2], [first, {"quote": "Round down.", "question": "More detail"}])
        assert any(row["role"] == "assistant" and row["content"] == "Private follow-up answer."
                   for row in server.requests[2]["messages"])
        view.write(ESC)
        view.expect("Main draft", "F4 Evidence", absent=("More detail",))
        # Search beyond the short workbench preview and keep the exact
        # question available in the local conversation map.
        command(view, "map rounding step", "Follow-ups: 1", "Draft", question)
        view.write(b"\r")
        view.expect("Private follow-up answer.", "More detail")
        view.write(F6)
        view.expect("Go to source", "Quote in the main conversation draft")
        view.write(b"\r")
        view.expect("Esc Latest", "Round down.", "Main draft", absent=("More detail",))
        view.write(ESC)
        view.expect("Main draft", absent=("Esc Latest",))
        # Reopening the same map after a language change must refresh cached
        # row labels as well as the title without changing the user's text.
        view.write(CTRL_L + b"zh-CN\r")
        view.expect("Main draft", "追问：1", "草稿")
        view.write(b"\x14")
        view.expect("会话导航", "追问：1", "草稿", "Why here?", absent=("Follow-ups: 1", "Draft"))
        view.write(ESC)
        view.expect("Main draft", "F4 证据")
        view.write(CTRL_L + b"en\r")
        view.expect("F4 Evidence", "Main draft", "Follow-ups: 1", absent=("追问：1",))
        command(view, "map follow-ups", "Follow-ups: 1", "Draft")
        view.write(b"\r")
        view.expect("Private follow-up answer.", "More detail")
        view.write(F6)
        view.expect("Go to source", "Quote in the main conversation draft")
        view.write(b"quote in the main\r")
        view.expect("Y Confirm", "Private follow-up answer.")
        view.write(b"y")
        view.expect("1 attached", "Main draft")
        view.quit()

    try:
        ws.open()
        assert len(ws.rows) == 2 and ws.state["draft"] == "Main draft"
        assert [r["text"] for r in ws.state["draftContext"]] == ["Private follow-up answer."]
        saved = ws.invoke("passageThread", {"action": "open", "anchor": lookup})
        assert saved["anchor"] == anchor and saved["draft"] == "More detail"
        assert len(saved["history"]) == 1 and not saved["busy"]
    finally:
        ws.close()
    assert len(server.requests) == 3

    # Explicitly change the selection this time, under an unconfigured
    # profile. Neither opening settings nor leaving it may submit a draft.
    other = root / "unconfigured"
    other.mkdir()
    with terminal(tui, other, project=root / "book", columns=84, rows=24) as view:
        view.expect("Main draft", "F9", "API URL")
        select(view, "Second example.")
        view.expect("Use this selection", "More detail", "Y Confirm")
        view.write(b"y")
        view.expect("Ask about this passage", "Second example.", "More detail", "F9", "API URL")
        view.write(b"\x15")
        view.submit("New draft\nKeep me", chat=False)
        view.expect("Model provider", "Draft kept", "API URL")
        view.resize(32, 12)
        view.expect("Draft kept. Not sent.", "API URL", "Model ID", "F5", "Esc")
        view.resize(84, 24)
        view.expect("Draft kept. Save your settings, then send when ready.")
        view.write(ESC)
        view.expect("New draft", "Keep me", "F9", "Second example.")
        view.write(b"!" + F9)
        view.expect("Model provider", "Type to replace")
        endpoint = f"http://127.0.0.1:{server.server_port}/v1"
        view.write(endpoint.encode() + b"\tlocal-fixture" + F5)
        view.expect("F5 Send", "Model settings saved.", "New draft", "Keep me!", "Second example.",
                    absent=("F9",))
        assert len(server.requests) == 3
        view.write(ESC)
        view.expect("Private follow-up answer.", "New draft", "Keep me!")
        view.write(ESC)
        view.expect("Main draft", "1 attached", "F4 Evidence")
        command(view, "map follow-ups", "Follow-ups: 1", "Draft")
        view.write(b"\r")
        view.expect("Private follow-up answer.", "Second example.", "New draft", "Keep me!")
        view.quit()
    try:
        ws.open()
        saved = ws.invoke("passageThread", {"action": "open", "anchor": lookup})
        assert saved["anchor"]["text"] == "Second example."
        assert saved["draft"] == "New draft\nKeep me!"
        assert saved["history"][0]["anchor"] == anchor
        assert ws.state["draft"] == "Main draft" and len(ws.rows) == 2
        assert [r["text"] for r in ws.state["draftContext"]] == ["Private follow-up answer."]
    finally:
        ws.close()
    assert len(server.requests) == 3

    if os.name != "nt":
        reconnect(tui, cli, root, server, lookup, saved)
    switch_answers(tui, cli, root, server)
    thread_style(tui, root, server)


def switch_answers(tui, cli, root, server):
    """Keep a different question under each answer to the same prompt."""
    server.plan.append(stream("Replacement text."))
    previous = "Keep me!" if os.name == "nt" else "Interrupted private question"
    with terminal(tui, root, columns=108, rows=30) as view:
        view.expect("Main draft", "Round down.", "Follow-ups: 1")
        menu(view, "Round down.", "Regenerate answer")
        view.expect("Main question", "Y Confirm")
        view.write(b"y")
        view.expect("Replacement text.", "Answer 2 of 2", "Main draft", "READY",
                    absent=("Follow-ups: 1", "Round down."))
        assert len(server.requests) == 4
        body = json.dumps(server.requests[-1])
        for text in (previous, "Private follow-up answer.", "More detail", "Main draft"):
            assert text not in body
        menu(view, "Replacement text.", "Ask separately")
        view.expect("F5 Send", "Replacement text.", absent=(previous,))
        view.write(b"Question on the replacement")
        view.write(ESC)
        view.expect("Main draft", "Answer 2 of 2", "Draft")
        menu(view, "Replacement text.", "Previous answer")
        view.expect("Answer 1 of 2", "Follow-ups: 1", "Main draft")
        command(view, "map follow-ups", "Follow-ups: 1", "Draft")
        view.write(b"\r")
        view.expect("Private follow-up answer.", previous, absent=("Question on the replacement",))
        view.write(ESC)
        view.expect("Main draft", "Answer 1 of 2")
        menu(view, "Round down.", "Next answer")
        view.expect("Replacement text.", "Answer 2 of 2", "Main draft")
        command(view, "map follow-ups", "Follow-ups", "Draft")
        view.write(b"\r")
        view.expect("F5 Send", "Question on the replacement", absent=(previous,))
        view.quit()
    assert len(server.requests) == 4


def thread_style(tui, root, server):
    """Keep speaker colors and search offsets across incomplete Markdown."""
    server.plan.extend([stream("First example 界\r\n~~~cpp\n\treturn 42;\r"),
                        stream("It is **independent**.")])
    with (patch.dict(os.environ, COLORTERM="truecolor", NO_COLOR=""),
          terminal(tui, root, columns=108, rows=30) as view):
        main = capture(view, b"", "Main draft", "Replacement text.", "Answer 2 of 2")
        command(view, "map follow-ups", "Follow-ups", "Draft")
        view.write(b"\r")
        view.expect("F5 Send", "Question on the replacement")
        reply = capture(view, F5, "Question on the replacement", "return 42;", "F6 Message actions")
        for label in (b"You", b"NeverD"):
            assert colored(reply, label) == colored(main, label)
        view.write(b"\r")
        view.expect("F5 Send")
        view.submit("Why **this**?\nNeverD", chat=False)
        # The user's Markdown stays literal. An unclosed fence in the first
        # answer must not turn the second answer into a code sample.
        view.expect("Why **this**?", "It is independent.", "F6 Message actions",
                    absent=("**independent**",))
        hit = capture(view, CTRL_F + b"independent", "Find  independent", "1/1",
                      "It is **independent**.")
        highlighted(hit, b"independent")
        view.resize(56, 14)
        view.expect("Find  independent", "1/1", "It is **independent**.")
        view.write(ESC)
        view.expect("It is independent.", absent=("Find  independent",))
        view.write(ESC)
        view.expect("Main draft", "Follow-ups: 2", "F4", absent=("return 42;",))
        view.quit()
    assert len(server.requests) == 6


def reconnect(tui, cli, root, server, lookup, saved):
    """Interrupt a private edit before the runtime can acknowledge it."""
    with terminal(tui, root, columns=98, rows=26) as view:
        view.expect("Main draft", "1 attached")
        command(view, "map follow-ups", "Follow-ups: 1", "Draft")
        view.write(b"\r")
        view.expect("Private follow-up answer.", "Keep me!")
        view.write(b"\r")
        view.expect("F5 Send", "Keep me!", "Second example.")
        children = subprocess.check_output(["pgrep", "-P", str(view.process.pid)]).split()
        assert len(children) == 1
        backend = int(children[0])
        os.kill(backend, signal.SIGSTOP)
        try:
            view.write(b"\x15Interrupted private question")
            view.expect("Interrupted private question", "F5 Send")
        finally:
            os.kill(backend, signal.SIGKILL)
        view.expect("Ctrl-R Reconnect")
        view.write(F10)
        view.expect("Interrupted input will be discarded.", "Ctrl-R Reconnect")
        view.write(b"\x12")
        view.expect("Reconnected.", "Main draft", "1 attached", absent=("Interrupted private question",))
        view.write(b"\x10view interrupted input\r")
        view.expect("Follow-ups", "Second example.", "Interrupted private question",
                    "Enter Ask about this passage")
        view.write(b"\r")
        view.expect("F5 Send", "Interrupted private question", "Second example.")
        view.quit()
    ws = Workspace(cli, server, root)
    try:
        ws.open()
        thread = ws.invoke("passageThread", {"action": "open", "anchor": lookup})
        assert thread["draft"] == "Interrupted private question"
        assert thread["anchor"] == saved["anchor"] and thread["history"] == saved["history"]
        assert ws.state["draft"] == "Main draft" and len(ws.rows) == 2
        assert [r["text"] for r in ws.state["draftContext"]] == ["Private follow-up answer."]
    finally:
        ws.close()
    assert len(server.requests) == 3


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
