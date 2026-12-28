#!/usr/bin/env python3
"""The worker's local Web document and object-scoped source reader."""

import hashlib
import json
import os
import sys
import tempfile
from pathlib import Path

from tool_session_test import Client, ok, tool


def document(client, path, data, dialect):
    path.write_bytes(data)
    report = ok(client, "document_web", {"path": str(path)})
    assert report["schema"] == "language-recovery-v1" and report["language"] == "Web"
    assert report["evidence"]["dialect"] == dialect
    assert report["input_sha256"] == hashlib.sha256(data).hexdigest()
    assert report["input_bytes"] == len(data) and report["root"] == 0
    sections = report["functions"]
    assert sections[0]["source"].encode() == data
    for index, section in enumerate(sections):
        assert section["id"] == index and section["status"] == "extracted_source"
        assert not section["instructions"]
        start, end = section["offset"], section["end_offset"]
        assert 0 <= start <= end <= len(data)
        assert section["source"].encode() == data[start:end]
    return sections[1:]


def sources(client, root):
    operations = client.hello["web"].get("operations", [])
    parsed = "source_analyze" in operations
    # Neither a nested function nor declaration-shaped text is a top-level node.
    body = "function outer() { function inner() {} return inner; }"
    data = ("// 中文\r\n" + body + "\nconst text = 'function fake() {}';\n").encode()
    path = root / "画布.JS"
    items = document(client, path, data, "JavaScript")
    assert [item["source"] for item in items] == ([body] if parsed else [])
    if parsed:
        assert items[0]["name"] == "outer" and items[0]["original_line"] == 2
        functions = ("export const sum = (x, y) => x + y, next = function step(n){ return n + 1; };\n"
                     "function 平方(n){ const nested = () => n; return nested() * n; }\n"
                     "const k = 4;\nexport default function(anon){ return anon; }")
        items = document(client, root / "exports.mjs", functions.encode(), "JavaScript")
        assert [s["name"] for s in items] == ["sum", "next", "平方", "function"], items
        assert items[0]["source"] == "sum = (x, y) => x + y"
        module = ("export " + body).encode()
        items = document(client, root / "code.mjs", module, "JavaScript")
        assert [item["source"] for item in items] == [body]
        # A .js file can be classic script or an ES module. Never require
        # users to rename it, or reinterpret explicit .cjs / .mjs files.
        standalone = root / "gallery.js"
        items = document(client, standalone, functions.encode(), "JavaScript")
        assert [s["name"] for s in items] == ["sum", "next", "平方", "function"], items
        assert ok(client, "document_web", {"path": str(standalone)})["evidence"]["source_type"] == "module"
        assert not document(client, root / "strict.cjs", module, "JavaScript")
        assert not document(client, root / "broken.js", b"export function (", "JavaScript")
        script = b"function classic() { with (scope) { return value; } }"
        assert len(document(client, standalone, script, "JavaScript")) == 1
        assert ok(client, "document_web", {"path": str(standalone)})["evidence"]["source_type"] == "script"
        # Crossing a parser page must not skip declarations or produce an
        # unbounded number of copies in the transport response.
        many = "".join(f"function f{i}() {{}}\n" for i in range(530)).encode()
        items = document(client, root / "many.cjs", many, "JavaScript")
        assert len(items) == 512 and items[-1]["source"] == "function f511() {}"
    html = (b"<!--<script>fake()</script>--><script src='ignored.js'>skip()</script>\n"
            b"<script>let a = 1;</script><script type='module'>export const b = 2;</script>")
    items = document(client, root / "index.htm", html, "HTML")
    expected = ["let a = 1;", "export const b = 2;"] if "html_analyze" in operations else []
    assert [item["source"] for item in items] == expected
    for name, dialect, text in [
        ("image.jsx", "JSX", b"const a = <div />;"),
        ("image.tsx", "TSX", b"const b: JSX.Element = <div />;"),
        ("style.css", "CSS", b"\xef\xbb\xbfbody {}\r\n\f"),
        ("broken.js", "JavaScript", b"function ??? {"),
    ]:
        assert not document(client, root / name, text, dialect)

    ok(client, "analysis_tools_open",
       {"path": str(path), "sha256": hashlib.sha256(data).hexdigest()})
    page = json.loads(tool(client, "list_script_code"))
    assert page["language"] == "web" and page["rows"][0][0] == 0
    for index, expected in enumerate([data, body.encode()] if parsed else [data]):
        text = tool(client, "read_script_code", {"function": index, "view": "source"})
        header, source = text.split("\n", 1)
        meta = json.loads(header)
        assert meta["language"] == "web" and source.encode() == expected
        assert meta["original_line"] == index + 1
        if index:
            assert page["rows"][1][1] == "outer · L2" and meta["name"] == "outer"


def source_offsets(client, root):
    # Keep exact terminators in the payload, but count rows the same as Qt.
    path = root / "newlines.js"
    lines = ["// one\r", "// two\u2028", "// three\u2029", "// four\r\n", "let n = 5;\n"]
    content = "".join(lines).encode()
    path.write_bytes(content)
    ok(client, "analysis_tools_open", {
        "path": str(path), "sha256": hashlib.sha256(content).hexdigest(),
    })
    listing = json.loads(tool(client, "list_script_code"))
    assert listing["rows"][0][3] == len(lines), listing
    for index, line in enumerate(lines):
        result = json.loads(tool(client, "read_script_code",
                                 {"offset": index, "limit": 1, "format": "json"}))
        assert result["text"] == line and result["offset"] == index, result
        assert result["complete"] == (index + 1 == len(lines))
        assert result["original_line"] == index + 1


def refusals(client, root):
    def reject(path, *codes):
        reply = client.call("document_web", {"path": str(path)})
        assert reply["status"] != "ok" and reply["error"]["code"] in codes, reply

    path = root / "input.css"
    for data in [b"\0", b"x\x7f", b"\xc0\x80", b"\xed\xa0\x80", b"\xf0\x80"]:
        path.write_bytes(b" " * 1024 + data)
        reject(path, "unsupported_encoding")
    path.write_bytes(b"\n" * 65536)
    reject(path, "budget_exceeded")
    path.write_bytes(b" " * (1024 * 1024 + 1))
    reject(path, "budget_exceeded")
    for name in ["input.ts", "input.json"]:
        ambiguous = root / name
        ambiguous.write_bytes(b"{}")
        reject(ambiguous, "unsupported")
    if os.name == "posix":
        path.write_bytes(b"body {}")
        alias = root / "alias.css"
        alias.symlink_to(path)
        reject(alias, "invalid_path", "read_failed")
        hardlink = root / "other.css"
        os.link(path, hardlink)
        reject(hardlink, "invalid_path")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="neverd-web-document-") as folder:
        with Client(sys.argv[1]) as worker:
            assert "document_web" in worker.hello["capabilities"]
            sources(worker, Path(folder))
            refusals(worker, Path(folder))
        with Client(sys.argv[1]) as worker:
            source_offsets(worker, Path(folder))
