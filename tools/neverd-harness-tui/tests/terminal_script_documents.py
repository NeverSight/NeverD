"""Read two project-bound documents in a PTY and resume the cited page."""

import json
import os
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F4, REPO, Workspace, run_fixture, terminal
from terminal_mouse import click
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


def search(view, mode, needle, *, from_page=False):
    view.write(b"f" if from_page else b"find\r")
    view.expect(re.compile(r"Find\s+·\s+(web|cil)"), "Functions", "Source")
    view.write(mode.encode() + b"\r")
    view.expect("Find", "Enter Apply", "Ctrl-U Clear")
    view.write(b"\x15" + needle.encode() + b"\r")


def search_documents(view, script, library, draft, token):
    inspect(view, script)
    search(view, "source", "MiDdLe ")
    view.expect("100 / 199", "L2 ", "// middle 1", "N Next", "Enter Open", "Esc Chat")
    view.resize(64, 20)
    view.expect("Enter Open", "A Attach", "N Next", "F Find in file", "Esc Chat")
    view.resize(88, 40)
    view.expect("R Show raw data", "F Find in file", "Esc Chat")
    view.write(b"n")
    view.expect("199 / 199", "L102 ", "// middle 101", "P Prev")
    view.write(b"\r")
    view.expect("Function evidence", "L104 ", "// middle 103")
    # The third hit on the second list page is line 104 of function 0.
    # Neither of those two result indices is the line's offset.
    view.write(b"L104\r")
    shown = view.expect("Function ID 0", "L104", "Enter Details", "// middle 103", "P Prev")
    assert "// middle 102" not in shown
    view.write(b"p")
    view.expect("199 / 199", "L102 ", "F Find in file", "Esc Chat")
    # Cancel both input and scope selection without creating a new record.
    click(view, "F Find in file")
    view.expect("Find", "Functions", "Source")
    view.write(b"source\r")
    view.expect("MiDdLe", "Enter Apply")
    if os.name != "nt":
        # A bracketed paste containing a newline must not silently join
        # two unrelated terms or overwrite the existing query.
        view.write(b"\x1b[200~first\r\nsecond\x1b[201~")
        held = view.expect("Enter a single line of text.", "MiDdLe")
        assert "first" not in held and "second" not in held
    view.write(b"\x15" + b"x" * 257 + b"\r")
    view.expect("Use at most 256 characters for this search.", "Enter Apply")
    view.write(ESC)
    view.expect("Find", "Functions", "Source")
    view.write(ESC)
    view.expect("199 / 199", "L102 ", "P Prev")
    # Return to a result far below the fold, even across width changes.
    view.write(b"\r")
    view.expect("Function evidence", "L104 ")
    view.write(b"L164\r")
    view.expect("Function ID 0", "L164", "Enter Details", "// middle 163")
    view.write(b"p")
    view.expect("L164 ", "// middle 163", "Enter Open")
    view.resize(108, 22)
    view.expect("│", "L164 ", "// middle 163")
    view.write(b"\r")
    view.expect("Function evidence", "L164 ", "// middle 163")
    view.write(ESC)
    view.expect("L164 ", "// middle 163", "Enter Open")
    view.resize(88, 40)
    view.expect("L164 ", "R Show raw data", "P Prev")
    view.write(b"p")
    view.expect("100 / 199", "L2 ", "N Next")
    # One supplementary character consumes two UTF-16 units but one scalar.
    search(view, "source", "x" * 254 + "针🍏", from_page=True)
    empty = view.expect("No results.", "0 / 0", "P Prev", "Enter Details")
    assert "Use at most" not in empty
    view.write(ESC)
    view.expect(draft)

    inspect(view, library)
    search(view, "functions", "l::aDd")
    view.expect("Find", token, "L::Add", "Enter Open")
    search(view, "instructions", "LDARG.1", from_page=True)
    view.expect("VM row ", "ldarg.1", "Enter Open")
    view.write(b"\r")
    view.expect("Function evidence", "VM row ")
    view.write(token.encode() + b"\r")
    view.expect("Function ID " + token, "VM row ", "ldarg.1", "Enter Details")
    view.write(b"p")
    view.expect("VM row ", "ldarg.1", "Enter Open")
    view.write(ESC)
    view.expect(draft)


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [], [], []
    ws = Workspace(cli, server, root)
    draft = "Compare the saved pages"
    try:
        ws.create({}, title="Document fixture")
        assert ws.invoke("updateToolAccess", "chat-only")
        script = ws.book / "chapter.js"
        lines = ["// Start of chapter", *(f"// middle {i}" for i in range(1, 200)),
                 "const lastPage = 42;"]
        script.write_bytes(("\n".join(lines) + "\n").encode())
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
        view.write(b"\x19")
        preview = view.expect("const lastPage = 42;", "OSC 52", "Y Confirm")
        assert "Start of chapter" not in preview and '"revision"' not in preview
        view.check_copy("const lastPage = 42;\n", "P Prev", "Last page")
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

    with terminal(tui, root, columns=88, mouse=True) as view:
        view.expect(draft, "1 attached")
        reopen(view, evidence)
        view.expect(evidence, "int32_t L__Add(", "R Show raw data")
        view.write(ESC)
        view.expect(draft)
        search_documents(view, script.name, library.name, draft, token)
        view.quit()

    searches = {f.parent: json.loads(f.read_bytes()) for f in ws.book.rglob("evidence.json")
                if f not in files}
    arguments = [r["arguments"] for r in searches.values()]
    assert len(arguments) == 8, arguments
    hits = {"part": "matches", "view": "source", "filter": "MiDdLe "}
    assert hits in arguments and dict(hits, offset=100) in arguments
    assert {"function": 0, "view": "source", "offset": 103} in arguments
    assert {"function": 0, "view": "source", "offset": 163} in arguments
    assert dict(hits, filter="x" * 254 + "针🍏") in arguments
    assert {"part": "functions", "filter": "l::aDd"} in arguments
    assert {"part": "matches", "view": "instructions", "filter": "LDARG.1"} in arguments
    assert any(a.get("function") == int(token) and a["view"] == "instructions"
               for a in arguments)

    # A Web match cannot change a root line into a function selector.
    folder, saved = next((p, r) for p, r in searches.items() if r["arguments"] == hits)
    content = folder / "content.txt"
    payload = json.loads(content.read_bytes())
    payload["rows"][0][0] = 4
    data = json.dumps(payload).encode()
    content.write_bytes(data)
    saved["bytes"] = len(data)
    (folder / "evidence.json").write_text(json.dumps(saved), encoding="utf-8")
    try:
        ws.open()
        assert ws.state["draft"] == draft
        assert [r["evidenceId"] for r in ws.state["draftContext"]] == [evidence]
    finally:
        ws.close()
    with terminal(tui, root, columns=96) as view:
        view.expect(draft)
        reopen(view, saved["id"])
        raw = view.expect('"rows"', '"offset"', "A Attach")
        assert "Enter Open" not in raw and "Show raw data" not in raw
        view.quit()
    print("Verified name, source and VM searches, saved results and individual row offsets.")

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
