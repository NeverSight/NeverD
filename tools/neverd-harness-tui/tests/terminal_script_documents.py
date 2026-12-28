"""Read two project-bound documents in a PTY and resume the cited page."""

import json
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F4, REPO, Workspace, run_fixture, terminal
from terminal_workspace import ESC, command


def inspect(view, name):
    command(view, "inspect", "Function evidence", name)
    view.write(name.encode() + b"\r")
    return view.expect("Function ID", "Functions", "Source")


def reopen(view, evidence):
    view.write(F4)
    view.expect("Open evidence by ID")
    view.write(b"open evidence by id\r")
    view.expect("Evidence ID or nd-evidence URL")
    view.write(evidence.encode() + b"\r")


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [], [], []
    ws = Workspace(cli, server, root)
    draft = "Compare the saved pages"
    try:
        ws.create({}, title="Document fixture")
        assert ws.invoke("updateToolAccess", "chat-only")
        script = ws.book / "chapter.js"
        script.write_bytes(b"// Start of chapter\n" + b"// middle\n" * 199 + b"const lastPage = 42;\n")
        # Only the managed metadata is read. The fixture is never executed.
        library = ws.book / "sample.dll"
        library.write_bytes((REPO / "unittests/Inputs/cil/Methods.dll").read_bytes())
        for i, path in enumerate((script, library)):
            ws.invoke("addObject", str(path))
            while len(ws.state["activeProject"]["objects"]) <= i:
                ws.read()
        objects = {o["name"]: o for o in ws.state["activeProject"]["objects"]}
        assert objects[script.name]["scriptLanguage"] == "web"
        assert objects[library.name]["scriptLanguage"] == "cil"
        ws.invoke("setDraft", draft)
    finally:
        ws.close()

    with terminal(tui, root, columns=96, rows=40) as view:
        view.expect(draft)
        screen = inspect(view, script.name)
        assert "Instructions" not in screen and "Component ID" not in screen
        view.write(b"source\r")
        screen = view.expect("Start of chapter", "N Next", "R Show raw data", "Enter Details")
        assert "lastPage" not in screen and "Last page" not in screen
        view.write(b"n")
        view.expect("const lastPage = 42;", "P Prev", "Last page")
        view.write(b"p")
        view.expect("Start of chapter", "N Next")
        view.write(ESC)
        view.expect(draft)

        inspect(view, library.name)
        view.write(b"functions\r")
        # This token is the real method ID, deliberately far from its list index.
        token = str(0x0600000F)
        screen = view.expect("Enter Open", "R Show raw data", "L::Add", token)
        assert '"columns"' not in screen
        view.write(b"r")
        view.expect('"columns"', '"rows"')
        view.write(b"r")
        view.expect("R Show raw data", "L::Add")
        # A split pane must keep translated field names and their counts
        # together. The first function may occupy several physical lines.
        view.resize(104, 30)
        view.expect("│", "Enter Open", "Revision", re.compile(r"Source \d+\b"),
                    re.compile(r"Instructions \d+\b"))
        view.write(b"\r")
        # A long list can scroll later actions, such as Attach, out of view.
        view.expect("Function evidence", token, "L::Add")
        view.write(token.encode() + b"\r")
        view.expect("int32_t L__Add(", "P Prev", "Function ID " + token)
        # Keep the method token with its label in the narrower side-by-side
        # evidence pane, independently of the filename and revision length.
        view.resize(112, 30)
        view.expect("Function ID " + token, "L::Add", "int32_t L__Add(")
        view.write(b"\r")
        menu = view.expect("Instructions", "Attach as reference", "Change review")
        assert "Propose rename" not in menu
        view.write(b"instructions\r")
        view.expect(re.compile(r"ldarg[.]1\b"), "P Prev", "Function ID " + token)
        view.write(b"p")
        view.expect("int32_t L__Add(", "P Prev")
        view.write(b"a")
        view.expect(draft, "1 attached")
        view.quit()

    try:
        ws.open()
        assert ws.state["draft"] == draft
        evidence = ws.state["draftContext"][0]["evidenceId"]
    finally:
        ws.close()
    files = list(ws.book.rglob("evidence.json"))
    records = [json.loads(f.read_bytes()) for f in files]
    source = next(r for r in records if r["id"] == evidence)
    assert source["objectId"] == objects[library.name]["id"]
    assert source["arguments"] == {"view": "source", "function": int(token)}
    assert not source.get("address")
    # Going back uses saved IDs and cannot repeat a read.
    assert len(records) == 5, [(r["tool"], r["arguments"]) for r in records]
    assert any(r["objectId"] == objects[script.name]["id"] and
               r["arguments"] == {"function": 0, "view": "source", "offset": 200}
               for r in records)

    with terminal(tui, root, columns=88) as view:
        view.expect(draft, "1 attached")
        reopen(view, evidence)
        view.expect(evidence, "int32_t L__Add(", "R Show raw data")
        view.quit()

    # Keep the original object binding but make the saved header disagree.
    # A mismatch must remain readable without inventing a navigation target.
    folder = next(f.parent for f in files if f.parent.name == evidence)
    text = folder / "content.txt"
    header, body = text.read_bytes().split(b"\n", 1)
    changed = {**json.loads(header), "function": 9}
    payload = json.dumps(changed).encode() + b"\n" + body
    text.write_bytes(payload)
    source["bytes"] = len(payload)
    (folder / "evidence.json").write_text(json.dumps(source), encoding="utf-8")
    with terminal(tui, root, columns=96) as view:
        view.expect(draft)
        reopen(view, evidence)
        raw = view.expect('"function": 9', "int32_t L__Add(")
        assert "Show raw data" not in raw
        view.write(b"\r")
        menu = view.expect("Attach as reference", "Change review")
        assert "Instructions" not in menu and "Open in the NeverD workbench" not in menu
        assert "Propose rename" not in menu
        view.quit()
    assert not server.requests
    print("Document pages, method IDs, view switching, attachment and mismatched metadata verified.")


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
