"""Browse local paths, return to the original field and confirm writes explicitly."""

from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import Workspace, run_fixture, stream, terminal
from terminal_workspace import command, CTRL_K, ESC

F2, F3, F6, CTRL_U = b"\x1bOQ", b"\x1bOR", b"\x1b[17~", b"\x15"


def expect_current_folder(view, name):
    # ConPTY can still be repainting the parent, which shows both "Select
    # folder" and the child's name on separate rows. Accept Enter only once
    # the selected action names the destination itself.
    view.expect(re.compile(rf"› +Select folder +· +{re.escape(name)} *$", re.M), "Parent folder")


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [
        stream("From the conversation."), stream("From the other project.")
    ], [], []
    other = root / "second volume"
    copies = other / "Review copies"
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Path fixture")
        assert ws.invoke("updateToolAccess", "chat-only")
        ws.ask("Save this exchange.")
        ws.invoke("setDraft", "Keep the draft")
        current = ws.state["activeId"]
        assert ws.invoke("createProject", "Other project", str(other)), ws.notices
        assert ws.invoke("updateToolAccess", "chat-only")
        ws.ask("Confirm the other project.")
        assert ws.invoke("renameSession", ws.state["activeId"],
                         ws.state["activeProject"]["sessionId"], "", "History route")
        copies.mkdir()
        assert ws.invoke("selectProject", current), ws.notices
    finally:
        ws.close()

    entries = ws.book / "Local files"
    entries.mkdir()
    for name, data in (("a-long.txt", "one hundred" * 12), ("z-short.txt", "ok"),
                       ("文件.txt", "example"), (".private", "hidden")):
        (entries / name).write_text(data, encoding="utf-8")
    output = ws.book / "Saved reports"
    report = output / "record.md"

    # Leave room for the filename in the one-line export notice even
    # when the host puts temporary projects under a long directory.
    notice = f"  Conversation exported to {report}.  "
    with terminal(tui, root, columns=max(125, len(notice.encode()))) as view:
        view.expect("Keep the draft")
        # Returning from cross-project search restores the second matching
        # row as well as the text, so Enter still opens the selected action.
        view.write(F2 + b"object\x1b[B")
        view.expect("Workspace", "object▎", "› + Add analysis object")
        view.write(CTRL_K)
        view.expect("Search projects and conversations", "object▎")
        view.write(ESC)
        view.expect("Workspace", "object▎", "› + Add analysis object")
        view.write(b"\r")
        view.expect("Analysis object path", "F3 Browse")
        # Cancelling a request also restores the cursor, even if a listing
        # arrives after the dialog has closed.
        view.write(b"book/abc" + b"\x1b[D" + F3)
        # Send a discrete key so ConPTY can distinguish Escape from a VT
        # prefix. Do not wait for the directory listing before cancelling.
        view.write(ESC)
        view.expect("book/abc", "F3 Browse")
        view.write(b"X")
        view.expect("book/abXc")
        view.write(CTRL_U + F3 + b"local")
        view.expect("Local files/", "F6 Locations")
        view.write(b"\r")
        files = view.expect("a-long.txt", "z-short.txt", "文件.txt")
        assert ".private" not in files and files.index("a-long.txt") < files.index("z-short.txt")
        # ConPTY can deliver the old listing a row at a time. The original
        # alphabetical frame contains all the same labels and sizes.
        view.write(F6 + b"size")
        view.expect("Locations", "size▎", "Size")
        view.write(b"\r")
        view.expect(re.compile(r"z-short\.txt[^\n]*2 B.*a-long\.txt", re.S), "F6 Locations")
        view.write(F6 + b"show hidden\r")
        view.expect(".private", "文件.txt")
        view.write("文件".encode() + b"\r")
        # Only fill the form. Esc must not add an object.
        view.expect("Analysis object path", "文件.txt", "F3 Browse")
        view.write(ESC)
        view.expect("Keep the draft")
        view.write(F2 + b"create project in directory\r" + F3)
        view.expect("Select folder", "Local files/")
        view.write(F6 + b"new folder\r")
        view.expect("New folder", "Enter Apply")
        view.write(b"../escape\r")
        view.expect("Cannot create this folder.")
        assert not (root / "escape").exists()
        view.write(CTRL_U + b"Saved reports\r")
        view.expect("Saved reports", "Y Confirm")
        view.write(ESC)
        view.expect("Select folder", "Local files/")
        assert not output.exists()
        view.write(F6 + b"new folder\rSaved reports\r")
        view.expect("Saved reports", "Y Confirm")
        view.write(b"y")
        expect_current_folder(view, output.name)
        assert output.is_dir()
        view.write(b"\r")
        view.expect("Directory for new project", "Saved reports", "F3 Browse")
        view.write(ESC)
        view.expect("Keep the draft", "Path fixture")
        assert not any(output.iterdir())
        command(view, "export", "Export conversation")
        view.write(b"export conversation\r")
        view.expect("F3 Browse", ".md")
        view.write(report.name.encode() + F3)
        view.expect("Saved reports/", "Select folder")
        view.write(b"saved reports\r")
        expect_current_folder(view, output.name)
        view.write(b"\r")
        view.expect("Saved reports", report.name, "Enter Apply")
        assert not any(output.iterdir())
        view.write(b"\r")
        view.expect("Keep the draft", "Conversation exported to", report.name)
        assert "From the conversation." in report.read_text(encoding="utf-8")

        # F2 lists only this project's chats. Expand a failed search to
        # other projects with Ctrl-K without retyping the conversation name.
        view.write(F2 + b"history route")
        view.expect("Workspace", "history route", "No matches.")
        view.write(CTRL_K)
        view.expect("Search projects and conversations", "history route▎", "History route", "F6")
        # Exporting a different project's chat must default to that project
        # without switching the currently open conversation.
        view.write(F6 + b"export conversation\r")
        view.expect("F3 Browse", ".md")
        view.write(b"other.md" + F3)
        directory = view.expect("Review copies/", "Select folder")
        assert "Saved reports/" not in directory
        view.write(b"review copies\r")
        expect_current_folder(view, copies.name)
        view.write(b"\r")
        view.expect("Review copies", "other.md", "Enter Apply")
        view.write(b"\r")
        view.expect("History route", "F6")
        assert "From the other project." in (copies / "other.md").read_text(encoding="utf-8")
        view.write(ESC)
        view.expect("Workspace", "history route", "No matches.", "Ctrl-K")
        view.write(CTRL_K + b"\r")
        view.expect("Other project", "History route", "From the other project.")
        command(view, "back", "Keep the draft", "Path fixture")
        view.quit()

    try:
        ws.open()
        assert ws.state["draft"] == "Keep the draft"
        assert not ws.state["activeProject"].get("objects")
    finally:
        ws.close()
    with terminal(tui, root, columns=128) as view:
        view.expect("Keep the draft")
        command(view, "objects", "Add multiple files")
        view.write(b"add multiple files\r")
        view.expect("One absolute file path per line", "F5 Save")
        first, second = entries / "a-long.txt", entries / "文件.txt"
        view.submit(f"{first}\nfile://example.invalid/share/test.txt", chat=False)
        view.expect("Check the path and file type.", "example.invalid")
        view.write(CTRL_U)
        view.submit(f'"{first}"\n{second.as_uri()}\n{first.as_uri()}', chat=False)
        preview = view.expect("Y Confirm", "Project  ·  Path fixture", "Files  ·  2",
                              "1.  ", "a-long.txt", "2.  ", "文件.txt")
        assert preview.count("a-long.txt") == 1
        view.write(ESC)
        view.expect("One absolute file path per line", "F5 Save", "a-long.txt")
        view.write(b"\x1b[15~")
        view.expect("Y Confirm", "Path fixture", "文件.txt")
        view.write(b"y")
        # The imports run independently. Wait until the project is idle and
        # confirm both rows in the TUI before closing the workspace.
        view.expect("READY", "Keep the draft", "Its file fingerprint is saved")
        command(view, "objects", "Add multiple files", first.name, second.name)
        view.quit()
    try:
        ws.open()
        assert ws.state["activeId"] == current and ws.state["draft"] == "Keep the draft"
        assert not ws.state.get("draftContext")
        assert sorted(row["name"] for row in ws.state["activeProject"]["objects"]) == [
            first.name, second.name
        ]
    finally:
        ws.close()
    assert len(server.requests) == 2


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
