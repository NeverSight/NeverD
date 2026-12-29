"""Capture a synthetic function in the worker and reuse the saved record from the TUI."""

import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_mouse import click
from terminal_session import F4, SAMPLE_INSTRUCTION, Workspace, native_elf, run_fixture, terminal
from terminal_syntax import capture, highlighted
from terminal_workspace import command, ESC


def group_inspection_reply(cli, marker, *args):
    """Deliver the real CLI's reply and its evidence notification together."""
    with subprocess.Popen([cli, *args], stdout=subprocess.PIPE) as process:
        pending = []
        for line in process.stdout:
            update = json.loads(line)
            if pending or (update["type"] == "workspace_state" and
                           update["values"].get("evidenceBusy")):
                pending.append(line)
                if update["type"] not in ("evidence_opened", "operation_error"):
                    continue
                assert any(json.loads(row)["type"] == "response" for row in pending)
                line = b"".join(pending)
                pending.clear()
                Path(marker).touch()
            sys.stdout.buffer.write(line)
            sys.stdout.buffer.flush()
        assert not pending
    return process.returncode


def check_fast_reply(tui, cli, root, address):
    # A separate POSIX installation lets the adjacent CLI group frames
    # without changing the real workspace, the worker, or the user's PATH.
    folder = root / "fast" / "bin"
    folder.mkdir(parents=True)
    for name in ("lib", "Frameworks"):
        source = tui.parent.parent / name
        if source.is_dir():
            (folder.parent / name).symlink_to(source, target_is_directory=True)
    program = folder / tui.name
    shutil.copy2(tui, program)
    marker = folder / "grouped"
    adapter = folder / "neverd-harness"
    launch = shlex.join([sys.executable, "-IB", str(Path(__file__).resolve()),
                         "--group-reply", str(cli), str(marker)])
    adapter.write_text(f'#!/bin/sh\nexec {launch} "$@"\n', encoding="utf-8")
    adapter.chmod(0o700)
    with terminal(program, root) as view:
        view.expect("Keep my draft")
        command(view, "inspect", "Function evidence", "sample.elf")
        view.write(b"\r" + hex(address).encode() + b"\rdisassembly\r")
        view.expect(SAMPLE_INSTRUCTION, "Last page", "A Attach")
        assert marker.is_file()
        view.quit()


def check_references(tui, root, ws, address, original):
    # Start with the worker's real empty reference snapshot and its verified
    # project binding. The following payloads only exercise presentation.
    with terminal(tui, root) as view:
        view.expect("Keep my draft", "1 attached")
        command(view, "inspect", "Function evidence", "sample.elf")
        view.write(b"\r" + hex(address).encode() + b"\r")
        view.expect("Cross references")
        view.write(b"cross references\r")
        view.expect("Incoming references", "No references found.", "R Show raw data")
        view.write(b"r")
        view.expect('"columns"', "R Cross references")
        view.write(b"\r")
        view.expect("Attach as reference", "Change review")
        view.write(ESC)
        view.expect('"columns"', "R Cross references")
        view.write(b"R")
        view.expect("Incoming references", "R Show raw data")
        view.write(b"a")
        view.expect("Keep my draft", "2 attached")
        view.quit()

    try:
        ws.open()
        ids = {item["evidenceId"] for item in ws.state["draftContext"]}
        assert len(ids) == 2 and original in ids
        evidence, = ids - {original}
    finally:
        ws.close()
    descriptor = next(p for p in (root / "book").rglob("evidence.json") if p.parent.name == evidence)
    record = json.loads(descriptor.read_bytes())
    assert record["tool"] == "list_xrefs"
    content = descriptor.with_name("content.txt")
    revision = record["revision"]

    def install(payload):
        text = json.dumps(payload, ensure_ascii=False, separators=(",", ":"))
        data = text.encode("utf-8")
        content.write_bytes(data)
        record["bytes"] = len(data)
        descriptor.write_text(json.dumps(record), encoding="utf-8")

    def open_snapshot(view):
        view.expect("Keep my draft")
        view.write(F4 + b"open evidence by id\r" + evidence.encode() + b"\r")

    source = {"revision": revision, "columns": ["location", "to", "kind"], "total": 8,
              "rows": [["示例.cpp:12", "0x401002", "call"], ["notes.md:21", "0x401020", "read"]]}
    install(source)
    with terminal(tui, root) as view:
        open_snapshot(view)
        screen = view.expect("Outgoing references", "2 / 8", "示例.cpp:12", "notes.md:21")
        assert screen.index("0x401002") < screen.index("call") < screen.index("示例.cpp:12")
        assert '"columns"' not in screen
        view.resize(38, 22)
        view.expect("Outgoing references", "0x401020", "notes.md:21")
        hit = capture(view, b"\x06" + "示例".encode(), "1/1", "Find  示例")
        highlighted(hit, "示例".encode())
        # The object header contains the inspected address (0x400078).
        # Search only the two addresses that belong to the reference rows.
        view.write(b"\x150x401\r")
        view.expect("2/2", "Find  0x401")
        view.resize(76, 23)
        view.expect("2/2", "notes.md:21")
        view.write(b"\x1bOP")
        view.expect("Keyboard", "Evidence", "A Attach", "R", "Show raw data")
        view.write(ESC)
        view.expect("Find  0x401", "2/2", "notes.md:21")
        view.write(b"\x15notes.md")
        view.expect("1/1", "Find  notes.md")
        view.write(ESC)
        view.expect("R Show raw data")
        view.write(b"R")
        view.expect('"columns"', "R Cross references")
        view.quit()

    # Jump by the desktop's groups of 24 without losing global search.
    # Making the location wrap must leave the same group in view.
    many = [[f"folder/long-path/item-{index:02d}.cpp:49", hex(0x402000 + index), "call"]
            for index in range(1, 59)]
    # The long kind changes the padding for the whole table when it fits.
    # A saved byte offset alone will land on a different row after a resize.
    many[-1][2] = "indirect call"
    install(dict(source, total=len(many), rows=many))
    with terminal(tui, root, columns=84, rows=18, mouse=True) as view:
        open_snapshot(view)
        view.expect("1–24 / 58", "N Next", "P Prev", "item-01.cpp")
        click(view, "N Next")
        view.expect("25–48 / 58", "item-25.cpp")
        view.write(b"r")
        view.expect('"columns"', "R Cross references")
        view.write(b"\r")
        view.expect("Attach as reference", "Change review")
        view.write(ESC)
        view.expect("R Cross references")
        view.write(b"R")
        view.expect("25–48 / 58", "item-25.cpp")
        view.resize(38, 18)
        view.expect("25–48 / 58", "0x402019", "item-25.cpp")
        # Resize while looking at the raw record, then in the actions list.
        view.write(b"r")
        view.expect('"revision"', "R Cross references")
        view.resize(84, 18)
        view.expect('"columns"', "R Cross references")
        view.write(b"r")
        page = view.expect("25–48 / 58", "item-25.cpp")
        assert "item-23.cpp" not in page
        view.write(b"\r")
        view.expect("Attach as reference", "Change review")
        view.resize(38, 18)
        view.expect("Attach as reference")
        view.write(ESC)
        view.expect("25–48 / 58", "0x402019", "item-25.cpp")
        view.write(b"N")
        view.expect("49–58 / 58", "item-49.cpp", "P Prev")
        click(view, "P Prev")
        view.expect("25–48 / 58", "item-25.cpp")
        view.write(b"\x06item-02")
        view.expect("1/1", "0x402002", "item-02.cpp")
        view.write(ESC)
        view.expect("N Next")
        view.write(b"r")
        view.expect('"revision"', "R Cross references")
        view.quit()

    # Never interpret an old revision, a malformed row or a contradictory
    # result count as a trusted table. Keep the page available verbatim.
    for malformed in (dict(source, revision="mismatch"), dict(source, rows=[[2, "x", "y"]]),
                      dict(source, total=1), dict(source, columns=["to", "to", "kind"])):
        install(malformed)
        with terminal(tui, root) as view:
            open_snapshot(view)
            screen = view.expect('"columns"', "A Attach")
            assert "R Show raw data" not in screen and "Outgoing references" not in screen
            view.quit()


def check_listing(tui, root, address, evidence):
    with terminal(tui, root) as view:
        view.expect("Keep my draft")
        command(view, "inspect", "Function evidence", "sample.elf")
        view.write(b"\r" + hex(address).encode() + b"\r")
        view.expect("Pseudocode", "Disassembly")
        view.write(b"pseudocode\r")
        screen = view.expect("return 7;", "R Show raw data")
        assert '"prelude_lines"' not in screen
        view.write(b"r")
        view.expect('"prelude_lines"', "R Pseudocode", "return 7;")
        view.write(ESC)
        view.expect("Keep my draft")
        view.quit()

    # Never fold a mismatched or incomplete header into verified metadata.
    descriptor = next(p for p in (root / "book").rglob("evidence.json") if p.parent.name == evidence)
    record = json.loads(descriptor.read_bytes())
    content = descriptor.with_name("content.txt")
    first, body = content.read_bytes().split(b"\n", 1)
    header = json.loads(first)
    for update in ({"revision": "stale"}, {"address": "0x123"}, {"complete": False},
                   {"representation": "c"}, {"warning": "Check the record."}):
        data = json.dumps(header | update, separators=(",", ":")).encode() + b"\n" + body
        content.write_bytes(data)
        record["bytes"] = len(data)
        descriptor.write_text(json.dumps(record), encoding="utf-8")
        with terminal(tui, root) as view:
            view.expect("Keep my draft")
            view.write(F4 + b"open evidence by id\r" + evidence.encode() + b"\r")
            screen = view.expect(SAMPLE_INSTRUCTION, '"revision"')
            assert "R Show raw data" not in screen
            view.quit()


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [], [], []
    ws = Workspace(cli, server, root)
    data, address = native_elf(False)
    try:
        ws.create({}, title="Worker fixture")
        assert ws.invoke("updateToolAccess", "chat-only")
        sample = ws.book / "sample.elf"
        sample.write_bytes(data)
        ws.invoke("addObject", str(sample))
        while not ws.state["activeProject"].get("objects"):
            ws.read()
        ws.invoke("setDraft", "Keep my draft")
    finally:
        ws.close()

    with terminal(tui, root) as view:
        view.expect("Keep my draft")
        command(view, "objects", "sample.elf", "Add analysis object")
        view.write(ESC)
        view.expect("Keep my draft")
        command(view, "inspect", "Function evidence", "sample.elf")
        view.write(b"\r" + hex(address).encode() + b"\r")
        view.expect("Pseudocode", "Disassembly", "Cross references", "Control flow")
        view.write(b"disassembly\r")
        shown = view.expect(SAMPLE_INSTRUCTION, "Last page", "A Attach", "R Show raw data")
        assert '"revision"' not in shown and '"next_address"' not in shown
        view.write(b"\x19")
        shown = view.expect(SAMPLE_INSTRUCTION, "OSC 52", "Y Confirm")
        assert '"revision"' not in shown and "ID  " not in shown
        view.write(ESC)
        view.expect(SAMPLE_INSTRUCTION, "R Show raw data")
        # A selected excerpt is plain text. Cancel its side-chat preview
        # before attaching the complete record by immutable ID.
        view.write(b"\x06eax")
        view.expect("F6 Select text", "Find  eax")
        view.write(b"\x1b[17~")
        view.expect("Enter Quote", "Ctrl-B Ask in side chat")
        view.write(b"\x02")
        preview = view.expect("Ask in side chat", "Y Confirm")
        assert "eax" in preview.lower() and "ID  " not in preview
        view.write(ESC)
        view.expect("Enter Quote", SAMPLE_INSTRUCTION)
        view.write(ESC)
        view.expect("R Show raw data", "A Attach")
        view.write(b"r")
        view.expect(SAMPLE_INSTRUCTION, '"revision"', '"next_address"', "R Disassembly")
        view.write(b"\r")
        view.expect("Copy", "Attach as reference")
        view.write(b"copy\r")
        view.expect('"revision"', '"next_address"', "OSC 52", "Y Confirm")
        view.write(ESC)
        view.expect('"revision"', "R Disassembly")
        view.write(b"R")
        shown = view.expect(SAMPLE_INSTRUCTION, "R Show raw data")
        assert '"revision"' not in shown
        view.write(b"\r")
        view.expect("Attach as reference", "Change review")
        view.write(b"attach as reference\r")
        view.expect("Keep my draft", "1 attached")
        view.quit()

    try:
        ws.open()
        assert ws.state["draft"] == "Keep my draft"
        assert ws.state["toolAccess"] == "chat-only"
        evidence = ws.state["draftContext"][0]["evidenceId"]
        assert evidence
    finally:
        ws.close()
    with terminal(tui, root) as view:
        view.expect("Keep my draft", "1 attached")
        view.write(F4 + b"open evidence by id\r" + evidence.encode() + b"\r")
        view.expect(SAMPLE_INSTRUCTION, evidence)
        view.write(ESC)
        view.expect("Keep my draft")
        view.quit()
    check_references(tui, root, ws, address, evidence)
    check_listing(tui, root, address, evidence)
    if os.name == "posix":
        check_fast_reply(tui, cli, root, address)
    assert not server.requests, "Reading a local record should not call a model"


if __name__ == "__main__":
    if sys.argv[1:2] == ["--group-reply"]:
        sys.exit(group_inspection_reply(*sys.argv[2:]))
    run_fixture(exercise, __doc__)
