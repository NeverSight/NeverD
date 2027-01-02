"""Read three saved UTF-8 evidence pages through the real Harness workspace."""

import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F4, Workspace, prepare, run_fixture, stream, terminal


def full_page(label, crossing):
    nominal = 256 * 1024
    # One physical source line occupies two display rows in the split view,
    # and one row after resizing to a 96-column single pane.
    lines = [f"{label} {i:04d} " + "word " * 15 + "\n" for i in range(3000)]
    body = "".join(lines).encode()
    return body[:nominal - 1].ljust(nominal - 1, b".") + crossing.encode()


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [stream("COPPER noted.")], [], []
    _, evidence_id = prepare(cli, server, root)
    descriptor = next(p for p in (root / "book").rglob("evidence.json")
                      if p.parent.name == evidence_id)
    # Keep the real worker's project and object binding. The fixture body
    # controls the exact byte offsets at which the runtime splits characters.
    first = full_page("FIRST", "界")
    middle = full_page("MIDDLE", "𐍈")
    last = b"LAST page payload"
    content = first + middle + last
    descriptor.with_name("content.txt").write_bytes(content)
    record = json.loads(descriptor.read_bytes())
    record["bytes"] = len(content)
    descriptor.write_text(json.dumps(record), encoding="utf-8")
    middle_range = f"Bytes {len(first) + 1}–{len(first) + len(middle)}"

    with terminal(tui, root) as view:
        view.expect("COPPER noted.")
        view.write(F4)
        view.expect("Open evidence by ID")
        view.write(b"open evidence by id\r")
        view.expect("Evidence ID or nd-evidence URL")
        view.write(evidence_id.encode() + b"\r")
        view.expect("Conversation", "sample.elf", "Revision 1", "ID  " + evidence_id,
                    f"Bytes 1–{len(first)}", "FIRST 0001", "N Next   A Attach")
        view.write(b"n")
        view.expect(middle_range, "MIDDLE 0001", "P Previous   R First   N Next")
        view.write(b"\x1b[6~")
        view.expect("MIDDLE 0022")
        view.resize(96)
        view.expect("MIDDLE 0022")
        view.resize(125)
        view.expect("MIDDLE 0022")
        # The action menu is local to the page, including the scroll position.
        view.write(b"\r")
        view.expect("Attach as reference")
        view.write(b"\x1b")
        view.expect(middle_range, "MIDDLE 0022", "P Previous   R First   N Next")
        view.write(b"n")
        view.expect(f"Bytes {len(first) + len(middle) + 1}–{len(content)}",
                    "Last page", "LAST page payload", "P Previous   R First   A Attach")
        view.write(b"p")
        view.expect(middle_range, "MIDDLE 0001")
        view.write(b"n")
        view.expect("Last page", "LAST page payload")
        view.write(b"r")
        view.expect(f"Bytes 1–{len(first)}", "FIRST 0001")
        # The same saved record is already attached to this draft. Byte navigation
        # must preserve the route back to its attachment, not reattach the record.
        view.write(b"\x1b")
        view.expect("1 attached", "F4 Evidence")
        view.write(b"\x10/attachments\r")
        view.expect("Draft attachments", evidence_id, "Enter Evidence")
        view.write(b"\r")
        view.expect("FIRST 0001", "Esc Back", absent=("A Attach",))
        view.write(b"n")
        view.expect(middle_range, "MIDDLE 0001", "Esc Back")
        view.write(b"n")
        view.expect("LAST page payload", "Esc Back")
        view.write(b"p")
        view.expect(middle_range, "MIDDLE 0001", "Esc Back")
        view.write(b"r")
        view.expect("FIRST 0001", "Esc Back", absent=("A Attach",))
        view.write(b"\x1b")
        view.expect("Draft attachments", evidence_id)
        view.write(b"\x1b")
        view.expect("1 attached", "COPPER noted.")
        view.quit()

    # A single saved record and an excerpt share one searchable summary.
    # Reflow it while looking at the JSON and again inside the original.
    ws = Workspace(cli, server, root)
    excerpt = "\n".join(f"return-{i:03d}  界 " + "column " * 10 for i in range(90))
    try:
        ws.open()
        ws.invoke("attachSelection", excerpt, "Reading notes", False)
    finally:
        ws.close()
    with terminal(tui, root, columns=68, rows=23) as view:
        view.expect("2 attached")
        view.write(b"\x10/attachments\r")
        view.expect("Enter Evidence", "R JSON", "return-000")
        view.write(b"\x06return-042")
        view.expect("1/1", "return-042")
        view.write(b"\x1b")
        view.expect("return-042", "Enter Evidence")
        view.write(b"r")
        view.expect('"evidenceId"', evidence_id, "R Details")
        view.resize(126, 23)
        view.expect('"evidenceId"', evidence_id, "R Details")
        view.write(b"\x1b")
        view.expect("return-042", "Enter Evidence", "R JSON")
        view.write(b"\r")
        view.expect("FIRST 0001", "Esc Back")
        view.resize(68, 23)
        view.expect("FIRST 0001", "Esc Back")
        view.write(b"\x1b")
        view.expect("return-042", "Enter Evidence", "R JSON")
        view.write(b"\x1b")
        view.expect("2 attached", "F4 Evidence")
        view.quit()
    assert len(server.requests) == 1, "Reading saved evidence started a model request"


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
