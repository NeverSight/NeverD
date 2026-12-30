#!/usr/bin/env python3
"""Read the documents the workbench opens, through object-scoped tools."""

import base64
import hashlib
import json
import sys
import tempfile
from pathlib import Path

from tool_session_test import Client, ok, tool


def fixture(suite, name):
    folder = Path(__file__).resolve().parents[3] / "unittests"
    entries = json.loads((folder / f"{suite}.json").read_bytes())["fixtures"]
    item = next(row for row in entries if name in (row.get("name"), row.get("id")))
    return base64.b64decode(item["bytes" if "bytes" in item else "data"])


def open_file(client, path):
    return ok(client, "analysis_tools_open", {
        "path": str(path), "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
    })


def rejected(client, name, args):
    reply = client.call("analysis_tool_call", {"name": name, "arguments": args})
    if reply["status"] == "error":
        assert reply["error"]["code"] == "invalid_request", reply
    else:
        assert reply["status"] == "ok" and reply["payload"].get("isError"), reply


def documents(executable, root):
    examples = [
        ("chunk.bin", "lua/fixtures/dumps", "5.4.8/capture/debug",
         "lua", "CLOSURE", "function("),
        ("jit", "lua/fixtures/dumps", "jit-W/capture/debug", "lua", "FNEW", "function("),
        ("Class.bin", "jvm/fixtures/classes", "java-17",
         "java", "invokespecial", "super();"),
        ("mixed.JAR", "jvm/fixtures/jars", "mixed", "java", "invokespecial", "super();"),
        ("program.dat", "python/fixtures/artifacts", "program0.pyc",
         "python", "LOAD_CONST", "def arithmetic"),
        ("members.pyz", "python/fixtures/artifacts", "members.pyz",
         "python", "LOAD_CONST", "def conditional"),
    ]
    for name, folder, key, language, opcode, snippet in examples:
        path = root / name
        path.write_bytes(fixture(folder, key))
        with Client(executable) as client:
            catalog = open_file(client, path)
            readers = set(catalog.get("readers", []))
            assert {"list_script_code", "read_script_code"} <= readers, (name, readers)
            tools = {item["name"]: item for item in catalog["tools"]}
            assert readers <= tools.keys()
            for reader in readers:
                assert tools[reader]["annotations"]["readOnlyHint"]
            assert "read_decompilation" not in tools
            overview = tool(client, "inspect_binary_overview")
            assert "read_script_code" in overview and str(root) not in overview, overview
            assert catalog.get("document") == language, catalog.keys()
            assert "load_error" not in catalog and "load_error" not in json.loads(overview)["metadata"]
            page = json.loads(tool(client, "list_script_code", {"limit": 1}))
            assert page["language"] == language and page["revision"] == "1", page
            assert page["columns"][:2] == ["id", "name"]
            assert len(page["rows"]) == 1
            if page["total"] > 1:
                assert page["next_offset"] == 1 and not page["complete"]
            # A hit names the same function and row as a normal read. It is
            # neither a VM PC nor a virtual address, even for bytecode inputs.
            query = dict(part="matches", view="instructions", filter=opcode.swapcase())
            hits = json.loads(tool(client, "list_script_code", query))
            assert hits["columns"] == ["id", "name", "offset", "text"]
            assert hits["view"] == "instructions" and hits["part"] == "matches"
            target, _, offset, excerpt = hits["rows"][0]
            assert opcode in excerpt and "\n" not in excerpt and "address" not in hits
            found = json.loads(tool(client, "read_script_code", dict(
                function=target, view=hits["view"], offset=offset, limit=1, format="json")))
            assert opcode in found["text"] and found["offset"] == offset
            text = tool(client, "read_script_code", {"view": "source"})
            header, body = text.split("\n", 1)
            assert snippet in body, text[:600]
            header = json.loads(header)
            assert header["language"] == language and header["view"] == "source"
            if key.startswith("jit"):
                assert header["function"] == 2  # VM root is not always row zero.
            args = {"view": "instructions", "function": header["function"]}
            if header.get("component") is not None:
                args["component"] = header["component"]
            instructions = tool(client, "read_script_code", args)
            assert opcode in instructions, instructions[:600]
            if language == "java":
                assert "#1" in instructions and "java/lang/Object.<init>" in instructions, instructions
            assert str(root) not in instructions
            first = json.loads(tool(client, "read_script_code",
                                    dict(args, format="json", limit=1)))
            assert first["next_offset"] == 1
            rest = json.loads(tool(client, "read_script_code",
                                   dict(args, format="json", offset=1)))
            assert first["text"] + rest["text"] == instructions.split("\n", 1)[1]
            for bad in ({"path": str(path)}, {"function": -1}, {"function": 999999},
                        {"component": 9999}, {"expected_revision": "0"},
                        {"offset": -1}, {"view": "decompile"}):
                rejected(client, "read_script_code", bad)
            path.write_bytes(b"not the same input")
            rejected(client, "read_script_code", {})
            rejected(client, "list_script_code", query)


def archive(executable, root):
    path = root / "multi.jar"
    path.write_bytes(fixture("jvm/fixtures/jars", "multi"))
    with Client(executable) as client:
        open_file(client, path)
        parts = json.loads(tool(client, "list_script_code", {"part": "components"}))
        ids = {row[1]: row[0] for row in parts["rows"]}
        assert ids["Sample.class"] == 3 and ids["Sample.java"] == 6
        by_default = json.loads(tool(client, "list_script_code"))
        assert by_default["component"] == 3
        component = ids["META-INF/versions/11/Sample.class"]
        # Filter before pagination; the second page must retain real IDs.
        members = [row for row in parts["rows"] if "sample" in row[1].lower()]
        assert len(members) >= 3
        for i, member in enumerate(members):
            matches = json.loads(tool(client, "list_script_code", dict(
                part="components", filter="sAmPlE", limit=1, offset=i)))
            assert matches["rows"] == [member] and matches["total"] == len(members)
            assert matches["next_offset"] == (None if i + 1 == len(members) else i + 1)
        functions = json.loads(tool(client, "list_script_code", {"component": component}))
        method = next(i for i, name, *_ in functions["rows"] if name.startswith("bucket"))
        names = json.loads(tool(client, "list_script_code", dict(component=component, filter="BuCkEt")))
        assert names["component"] == component and names["rows"][0][0] == method
        assert names["total"] == 1 and names["complete"]
        assert not json.loads(tool(client, "list_script_code", {"filter": "absent"}))["rows"]
        for bad in (dict(filter=[]), dict(filter="x" * 257), dict(filter="x", offset=999),
                    dict(part="components", view="source"), dict(view="source"),
                    dict(part="matches", filter="hello"), dict(part="matches", view="source"),
                    dict(part="matches", view="source", filter=""),
                    dict(part="matches", view="source", filter="a\nb"),
                    dict(part="matches", view="instructions", filter="op", path=str(path))):
            rejected(client, "list_script_code", bad)
        for view, expected in [("source", "case -8"), ("instructions", "lookupswitch")]:
            page = json.loads(tool(client, "read_script_code", {
                "component": component, "function": method, "view": view, "format": "json",
            }))
            assert page["component"] == component and page["function"] == method
            assert expected in page["text"], page
            hits = json.loads(tool(client, "list_script_code", dict(
                component=component, part="matches", view=view, filter=expected)))
            assert hits["component"] == component and hits["view"] == view
            row = next(hit for hit in hits["rows"] if hit[0] == method)
            assert expected in page["text"].splitlines()[row[2]] and expected in row[3]
            if view == "instructions":
                assert "-8:28" in page["text"] and "default:34" in page["text"], page
        rejected(client, "read_script_code", {"component": 6, "view": "instructions"})
        rejected(client, "read_script_code", {"component": 1})
        assert "class Sample" in tool(client, "read_script_code", {"component": 6})


def vm_documents(executable, root):
    # Both inputs are renamed: route by module/CLR metadata, not by suffix.
    dll = Path(__file__).resolve().parents[3] / "unittests/Inputs/cil/Methods.dll"
    module = bytes.fromhex(
        "0061736d0100000001070160027f7f017f02090103656e76016600000303020000"
        "070d020361646400010373756200020a11020700200020016a0b0700200020016b0b")
    for language, content, name, source, arg in [
        ("cil", dll.read_bytes(), "L::Add", "int32_t L__Add(", "ldarg.1"),
        ("wasm", module, "add", "int32_t add(", "local.get  1"),
    ]:
        path = root / (language + ".bin")
        path.write_bytes(content)
        with Client(executable) as client:
            catalog = open_file(client, path)
            assert catalog.get("document") == language, catalog.keys()
            names = {t["name"] for t in catalog["tools"]}
            assert {"list_script_code", "read_script_code", "read_file_bytes"} <= names
            assert not {"read_decompilation", "list_functions"} & names, names
            overview = json.loads(tool(client, "inspect_binary_overview"))
            assert "load_error" not in overview["metadata"] and "functions" not in overview
            assert "read_script_code" in overview["metadata"]["readers"]
            page = json.loads(tool(client, "list_script_code"))
            assert page["language"] == language
            method = next(row[0] for row in page["rows"] if row[1] == name)
            assert method == (0x0600000F if language == "cil" else 1)
            if language == "wasm":
                assert {"list_wasm_module", "read_wasm_source"} <= names
                summary = json.loads(tool(client, "list_wasm_module", {"part": "summary"}))
                assert summary["imported_functions"] == 1 and summary["defined_functions"] == 2
                query = {"part": "instructions", "function_index": method, "limit": 2}
                first = json.loads(tool(client, "list_wasm_module", query))
                assert first["next_offset"] == 2 and first["items"][0]["pc"] == 0
                second = json.loads(tool(client, "list_wasm_module", dict(query, offset=2)))
                assert second["complete"] and second["items"][0]["opcode"] == "i32.add"
                assert second["items"][0]["offset"] == first["code_offset"] + 4
                flow = json.loads(tool(client, "list_wasm_module",
                                       {"part": "flow", "function_index": method}))
                assert flow["analysis_complete"]
                assert flow["items"][-1]["kind"] == "return"
                assert flow["items"][-1]["origin"]["opcode"] == "i32.add"
                assert flow["summaries_built"] == 1 and flow["summary_hits"] == 0
                fresh = json.loads(tool(client, "list_wasm_module",
                                        {"part": "flow", "function_index": method,
                                         "reuse_summaries": False}))
                assert fresh["items"] == flow["items"]
                route = json.loads(tool(client, "list_wasm_module",
                                        {"part": "path", "function_index": method,
                                         "target_index": 0, "max_depth": 1}))
                assert route["analysis_complete"] and not route["found"]
                rejected(client, "list_wasm_module", {"part": "data", "target_index": 0})
                rejected(client, "list_wasm_module", {"max_depth": 1})
                rejected(client, "list_wasm_module", {"reuse_summaries": False})
                by_id = json.loads(tool(client, "read_wasm_source",
                                        {"function_index": method, "format": "json"}))
                assert source in by_id["text"] and by_id["function_index"] == method
                rejected(client, "list_wasm_module", dict(query, function_index=0))
                rejected(client, "list_wasm_module", dict(query, path=str(path)))
                rejected(client, "read_wasm_source", {"function": "sub", "function_index": 1})
                rejected(client, "read_wasm_source", {"function_index": 0})
            else:
                assert not {"list_wasm_module", "read_wasm_source"} & names
            args = {"function": method, "format": "json"}
            code = json.loads(tool(client, "read_script_code", args))
            assert source in code["text"] and "neverd.entry:" not in code["text"], code
            assert code["function"] == method and str(root) not in code["text"]
            insns = json.loads(tool(client, "read_script_code", dict(args, view="instructions")))
            assert arg in insns["text"] and insns["total_lines"] == 4, insns
            hits = json.loads(tool(client, "list_script_code", {
                "part": "matches", "view": "instructions", "filter": arg.upper()}))
            row = next(hit for hit in hits["rows"] if hit[0] == method)
            assert row[1] == name and row[2] == 1 and row[3] == insns["text"].splitlines()[1]
            for bad in ({"component": 1}, {"function": 0}, {"address": "0x1"}):
                rejected(client, "read_script_code", bad)
            if language == "cil":
                guarded = next(row[0] for row in page["rows"] if row[1] == "L::Guarded")
                rejected(client, "read_script_code", {"function": guarded, "view": "source"})
                assert "ret" in tool(client, "read_script_code", {"function": guarded})


    # The two representations of the same function must never share a page.
    path = root / "views.wasm"
    path.write_bytes(bytes.fromhex(
        "0061736d01000000 01060160017f017f 03020100 0503010001"
        "07080104706169720000 0a10010e002000412a36020420002802080b"))
    with Client(executable) as client:
        open_file(client, path)
        args = {"function_index": 0, "format": "json"}
        raw = json.loads(tool(client, "read_wasm_source", args))["text"]
        viewed = json.loads(tool(client, "read_wasm_source",
                                 dict(args, infer_fields=True)))["text"]
        assert "->field_" not in raw and "->field_4 = 42" in viewed
        assert "->field_8" in viewed
        assert raw == json.loads(tool(client, "read_wasm_source", args))["text"]


def invalid_documents(executable, root):
    # A positive signature is only a routing hint. Surface the decoder's
    # refusal, not an empty list, a fabricated native image or a path.
    for name, content in (("bad.wasm", b"\0asm\x01\0\0\0\x04"),
                          ("bad.luac", b"\x1bLua\x54\0"),
                          ("bad.pyc", b"\x61\r\r\n")):
        path = root / name
        path.write_bytes(content)
        with Client(executable) as client:
            open_file(client, path)
            for reader in ("read_script_code", "list_script_code"):
                result = ok(client, "analysis_tool_call", {"name": reader, "arguments": {}})
                assert result.get("isError") and str(root) not in str(result)
                error = json.loads(result["content"][0]["text"])["error"]
                assert error["code"] == "malformed", error


def originals(executable, root):
    for name, content in [("a.py", "print('example')\n"), ("a.lua", "return 7\r\n"),
                          ("Demo.java", "class Demo {}\n")]:
        path = root / name
        # The reader preserves source bytes. Test both line endings on every host.
        path.write_bytes(content.encode("utf-8"))
        with Client(executable) as client:
            open_file(client, path)
            page = json.loads(tool(client, "read_script_code", {"format": "json"}))
            assert page["status"] == "extracted_source" and page["text"] == content
            rejected(client, "read_script_code", {"view": "instructions"})
    path = root / "plain.bin"
    path.write_bytes(b"plain input")
    with Client(executable) as client:
        catalog = open_file(client, path)
        assert "list_script_code" not in {t["name"] for t in catalog["tools"]}
        rejected(client, "read_script_code", {})


def run(executable):
    with tempfile.TemporaryDirectory(prefix="neverd-documents-") as temp:
        for test in (documents, archive, originals, vm_documents, invalid_documents):
            test(executable, Path(temp))


if __name__ == "__main__":
    run(sys.argv[1])
