"""Review a saved file, stage one hunk and navigate local Git history in a throwaway repository."""

import os
import re
from pathlib import Path
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_mouse import click
from terminal_session import Workspace, run_fixture, terminal
from terminal_syntax import capture, colored
from terminal_workspace import command, ESC


def exercise(tui, cli, root, server):
    if not shutil.which("git"):
        print("Git is unavailable on this host")
        return
    if os.name == "posix":
        # Exercise a project reached through an alias such as /var on macOS.
        # Its editor still needs Git markers and the unsaved-file guard.
        directory = root / "workspaces"
        directory.mkdir()
        alias = root / "projects"
        alias.symlink_to(directory, target_is_directory=True)
        root = alias
    server.plan, server.requests, server.times = [], [], []
    ws = Workspace(cli, server, root)
    for name in list(os.environ):
        if name.startswith("GIT_"):
            os.environ.pop(name)
    os.environ.update(COLORTERM="truecolor", NO_COLOR="",
                      GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=str(root / "no-global-config"),
                      GIT_TERMINAL_PROMPT="0", GIT_CEILING_DIRECTORIES=str(root))

    def git(*args):
        return subprocess.check_output(["git", "-C", str(ws.book), *args],
                                       encoding="utf-8").strip()

    try:
        ws.create({}, title="Repository fixture")
        ws.invoke("setDraft", "Still writing")
    finally:
        ws.close()
    git("init", "-q", "--initial-branch=main")
    git("config", "user.name", "Fixture")
    git("config", "user.email", "fixture@example.invalid")
    git("config", "core.hooksPath", str(root / "no-hooks"))
    note = ws.book / "story.txt"
    original = "start\n" + "\n".join(f"body {n}" for n in range(20)) + "\nend\n"
    original = original.replace("body 1\n", "body 1 │ 对照\t甲\n")
    # A long shared line requires horizontal scrolling after resize.
    original = original.replace("body 2\n", "body 2 " + "示例" * 9 + "END\n")
    note.write_bytes(original.encode())
    sibling = ws.book / "z-note.txt"
    sibling.write_bytes(b"one\n")
    git("add", "--", "story.txt", "z-note.txt")
    git("commit", "-qm", "First edition")
    changed = original.replace("start", "opening").replace(
        "body 0", "body altered 0").replace("end", "closing")
    changed = changed.replace("甲", "乙")
    note.write_bytes(changed.encode())
    sibling.write_bytes(b"two\n")

    with terminal(tui, root, mouse=True) as view:
        view.expect("Still writing")
        command(view, "git", "Trust and open Git", "Y Confirm")
        view.write(ESC)
        view.expect("Still writing")
        command(view, "git", "Trust and open Git")
        view.write(b"y")
        view.expect("Source control", "main", "Changes")
        view.write(b"Project files\rstory.txt")
        view.expect("Project files", "story.txt", "·M", "F6 Details")
        view.write(b"\x1b[17~")
        view.expect("Edit file", "Changes", "Copy relative path")
        view.write(b"Changes\r")
        view.expect("View diff", "+opening", "+closing", "F7", "Next changed file")
        view.write(b"N")
        view.expect("z-note.txt", "+two", "Previous changed file")
        click(view, "Previous changed file")
        view.expect("story.txt", "+opening", "+closing")
        view.write(b"\x1b[18~")
        view.expect("1/2", "Stage block", "+opening", "Ctrl-O")
        view.write(b"\x1b[18~")
        view.expect("2/2", "Stage block", "+closing")
        view.write(b"\x0f")
        view.expect("Ln 22, Col 1", "~ 22  closing", "F7 Next change")
        view.write(b"#")
        edited = view.expect("#closing", "* story.txt")
        assert "~ 22" not in edited and "F7 Next change" not in edited
        # Return directly from an edit. The block still shows the saved
        # patch, but staging it must no longer be offered.
        view.write(ESC)
        blocked = view.expect("2/2", "F8", "+closing")
        assert "Stage block" not in blocked and "Ctrl-O" not in blocked
        assert note.read_text(encoding="utf-8") == changed
        assert not git("diff", "--cached")
        view.write(ESC)
        view.expect("View diff", "+opening", "+closing")
        view.write(b"\r")
        blocked = view.expect("Edit file", "Git shows saved files only")
        assert "Stage file" not in blocked and "Stage selected lines" not in blocked
        view.write(b"Edit file\r")
        view.expect("#closing", "* story.txt")
        view.write(b"\x1a")  # Undo restores the saved text and its markers.
        view.expect("~ 22  closing", "F7 Next change")
        view.write(b"\x1b[18~")
        view.expect("2/2", "Stage block", "+closing")
        view.write(b"\x1b[19~")
        view.expect("1/2", "Stage block", "+opening")
        view.write(ESC)
        view.expect("Ln 22, Col 1", "F8 Previous change")
        click(view, "~ 22")
        view.expect("2/2", "+closing", "Stage block")
        view.write(ESC)
        view.expect("Ln 22, Col 1", "F8 Previous change")
        view.write(b"\x0f")
        view.expect("Search changes in this file", "File history")
        view.write(b"Search changes\r")
        view.expect("opening", "closing")
        view.write(b"opening\r")
        view.expect("Stage block", "+opening")
        view.write(b"\r")
        view.expect("Y Confirm", "+opening")
        view.write(b"y")
        view.expect("Commit staged", "Changes", "Staged")
        assert "+opening" in git("diff", "--cached")
        assert "+closing" not in git("diff", "--cached")
        assert "+closing" in git("diff")
        assert "+body altered 0" in git("diff", "--cached")
        view.write(b"staged\rstory.txt\r")
        staged_diff = view.expect("View diff", "+opening")
        assert "Next changed file" not in staged_diff
        view.write(b"\redit file\r")
        staged = view.expect("story.txt", "closing", "Ctrl-S")
        assert "~ 22" not in staged and "F7 Next change" not in staged
        view.write(b"\x0fstaged\r")
        view.expect("View diff", "+opening")
        output = capture(view, b"\rcompare side by side\r", "Compare side by side",
                         "-start", "+opening", "Unstage selected lines", "body 1 │ 对照")
        if os.name != "nt":
            assert colored(output, b"-start") != colored(output, b"+opening")
        assert "←" not in view.screen.text(), view.screen.text()
        view.resize(73, 25)
        output = capture(view, None, "-body 0", "+body altered 0", "Unified diff", "body 1 │ 对照")
        split = view.screen.text()
        if os.name != "nt":
            assert colored(output, b"-body 0") != colored(output, b"+body ")
            # An inserted word and a single wide glyph after an expanded tab.
            change = rb"\x1b\[[0-9;]*48;2;55;55;55m(?:\x1b\[[0-9;]*m)*"
            for token in ("altered", "甲", "乙"):
                assert re.search(change + token.encode(), output), (token, output[-2500:])
        # Use the row the terminal displayed after resizing. The two columns
        # share a row for each replacement, unlike a unified patch.
        number = re.search(r"(?m)^\s*(\d+) +2 -body 0[^\n]*\+body altered 0", split)
        assert number and "END" not in split and "←" in split, split
        view.write(b"\x1b[C" * 3)
        scrolled = view.expect("示例END")
        assert scrolled.count("示例END") == 2, scrolled
        view.write(b"\x1b[D" * 3)
        view.expect("-body 0", "+body altered 0", "body 1 │ 对照")
        click(view, "Unstage selected lines")
        view.expect("Unstage selected lines", "12-18")
        first = int(number.group(1))
        view.write(f"{first}-{first + 1}\r".encode())
        selected = view.expect("Y Confirm", "-body 0", "+body altered 0", "甲", "乙")
        assert "+opening" not in selected
        view.write(b"y")
        view.expect("Source control", "Staged", "Commit staged")
        view.resize(125)
        view.expect("Source control", "Staged", "Commit staged")
        assert "+body altered 0" not in git("diff", "--cached")
        assert "乙" not in git("diff", "--cached") and "乙" in git("diff")
        assert "+opening" in git("diff", "--cached")
        assert "+body altered 0" in git("diff")
        view.write(b"commit staged\r")
        view.expect("Commit message")
        view.submit("Change only the opening")
        view.expect("Y Confirm", "Only staged changes", "story.txt")
        view.write(ESC)
        view.expect("Source control", "Staged")
        assert git("log", "-1", "--format=%s") == "First edition"
        view.write(b"commit staged\r")
        view.expect("Commit message")
        view.submit("Change only the opening")
        view.expect("Y Confirm", "Only staged changes")
        view.write(b"y")
        view.expect("Committed locally.", "Source control")
        assert git("log", "-1", "--format=%s") == "Change only the opening"
        assert "+closing" in git("diff")
        view.write(b"commit history\r")
        view.expect("First edition", "Change only the opening", "Fixture")
        view.write(b"Change only\r")
        view.expect("Copy commit ID")
        view.write(b"\r")
        view.expect("Changed files", "story.txt")
        view.write(b"\r")
        view.expect("View diff", "+opening", git("rev-parse", "HEAD")[:8])
        assert "+closing" not in view.screen.text()
        view.quit()
    assert not git("remote")
    assert not server.requests


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
