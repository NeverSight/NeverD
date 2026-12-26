"""Keep source text and byte positions intact across previews, modes and edits."""

import os
from pathlib import Path
import re
import sys
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import Workspace, run_fixture, stream, terminal
from terminal_workspace import command, CTRL_S, ESC
from terminal_documents import CTRL_G, CTRL_O, CTRL_Z


def capture(view, keys, *expected):
    read = view.transport.read
    output = bytearray()

    def receive(timeout):
        data = read(timeout)
        output.extend(data)
        return data

    with patch.object(view.transport, "read", receive):
        if keys:
            view.write(keys)
        view.expect(*expected)
    return bytes(output)


def highlighted(output, token):
    if os.name == "nt":
        return  # ConPTY can rewrite SGR. Its checks use the rendered text.
    highlight = rb"\x1b\[(?:[0-9]+;)*7(?:;[0-9]+)*m(?:\x1b\[[0-9;]*m)*"
    assert re.search(highlight + re.escape(token), output), (token, output[-1800:])


def colored(output, token):
    # ConPTY can quantize or coalesce SGR. Check text and navigation there.
    if os.name != "nt":
        pattern = rb"\x1b\[[0-9;]*38;2;(\d+;\d+;\d+)m(?:\x1b\[[0-9;]*m)*" + re.escape(token)
        match = re.search(pattern, output)
        assert match, (token, output[-2400:])
        return match.group(1)


def limited_colors(tui, root):
    # A plain PTY answers no terminal probes. Exercise the ANSI fallback
    # without inheriting a desktop terminal's color capability hints.
    for no_color in ("", "1"):
        with patch.dict(os.environ, TERM="linux", TERM_PROGRAM="", COLORTERM="",
                        WT_SESSION="", NO_COLOR=no_color):
            with terminal(tui, root, columns=94, rows=22) as view:
                data = capture(view, b"", "Draft survives", "中文", "return 42;")
                if no_color:
                    assert not re.search(rb"\x1b\[(?:\d+;)*(?:[34][0-8]|9[0-7]|10[0-7])[;m]", data)
                else:
                    warm = rb"\x1b\[(?:\d+;)*93(?:;\d+)*m(?:\x1b\[[0-9;]*m)*"
                    for token in (b"return", b"NeverD"):
                        assert re.search(warm + token, data), token
                view.quit()


def exercise(tui, cli, root, server):
    code = 'int main() {\n\tconst char *word = "中文";\n\treturn 42;\n}'
    reply = ("## A small example\n**中文** uses `answer()` and *more*. x*y*z\n"
             "~~~cpp\n" + code + "\n~~~")
    server.plan, server.requests, server.times = [stream(reply)], [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Code display")
        assert ws.invoke("updateToolAccess", "chat-only")
        ws.ask("Show an example")
        ws.invoke("setDraft", "Draft survives")
    finally:
        ws.close()

    name = ws.book / "small.cpp"
    source = (code + "\n/* first line\n" + "still a comment\n" * 500 +
              "inside-comment\n*/\nint finalValue = 7;\n")
    name.write_bytes(source.encode())
    script = ws.book / "launch"
    script.write_bytes(b"#!/usr/bin/env python3\nprint('hello')\n")
    tabbed = ws.book / "tabbed.txt"
    tabbed.write_bytes(("\tPrevious\r\n" * 60 + "\tA😀界Z\r\nNext\r\n").encode())
    with patch.dict(os.environ, COLORTERM="truecolor", NO_COLOR=""):
        with terminal(tui, root, columns=94, rows=22) as view:
            data = capture(view, b"", "Draft survives", "中文", "return 42;")
            colored(data, b"return")
            assert "中文 uses answer() and more. x*y*z" in view.screen.text()
            assert "## A small" not in view.screen.text()
            # Offsets in a preview follow the terminal's CRLF and tab
            # expansion. A supplementary character still occupies one column
            # in the source location, even when displayed at double width.
            command(view, "files tabbed:61:4", "Project files", "tabbed.txt:61:4")
            hit = capture(view, b"\r", "tabbed.txt:61:4", "A😀界Z")
            colored(hit, "界".encode())
            view.write(CTRL_O)
            view.expect("Ln 61, Col 4", "A😀界Z")
            view.write(ESC)
            view.expect("Draft survives")
            command(view, "files small.cpp", "Project files", "small.cpp")
            data = capture(view, b"\r", "const char", "中文", "return 42;")
            colored(data, b"42")
            view.write(b"\r")
            view.expect("Select language mode: C++", "Edit file")
            view.write(b"language mode\r")
            view.expect("Search languages or extensions", "Automatic")
            view.write(b"plain text\r")
            view.expect("return 42;", "still a comment")
            view.write(b"\r")
            view.expect("Select language mode: Plain text")
            view.write(b"edit file\r")
            view.expect("Ln 1, Col 1", "C++", "return 42;")
            view.write(CTRL_O + b"language mode\r")
            view.expect("Search languages or extensions")
            view.write(b"plain text\r")
            view.expect("Plain text", "Ln 1, Col 1")
            view.write(CTRL_O + b"language mode\rhpp\r")
            view.expect("C++", "Ln 1, Col 1")
            data = capture(view, CTRL_G + b"507\r", "Ln 507, Col 1", "inside-comment", "finalValue")
            colored(data, b"inside-comment")
            colored(data, b"7")
            view.write(CTRL_G + b"2:2\r")
            view.expect("Ln 2, Col 2", "const char")
            view.write("表".encode())
            view.expect("Ln 2, Col 3", "表const char")
            view.write(CTRL_Z + CTRL_S)
            view.expect("Saved small.cpp", "Ln 2, Col 2")
            view.write(ESC)
            view.expect("Draft survives")
            command(view, "open launch", "Python", "print('hello')")
            view.write(ESC)
            view.expect("Draft survives")
            view.quit()
    if os.name != "nt":
        limited_colors(tui, root)
    assert name.read_bytes() == source.encode()
    assert len(server.requests) == 1
    try:
        ws.open()
        assert ws.rows[-1]["text"] == reply
        assert ws.state["draft"] == "Draft survives"
    finally:
        ws.close()


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
