#!/usr/bin/env python3
"""Real native C ABI mapped pages through worker IPC; old engines skip explicitly."""
import argparse
from pathlib import Path
import os
import re
import struct
import tempfile
from unittest.mock import patch
from transport_test import Client


def native_elf(arm64, base, code=None):
    if code is None:
        code = bytes.fromhex("e0008052c0035fd6" if arm64 else "b807000000c3")
    entry = base + 120
    ident = b"\x7fELF\x02\x01\x01" + bytes(9)
    header = struct.pack("<16sHHIQQQIHHHHHH", ident, 2, 183 if arm64 else 62, 1,
                         entry, 64, 0, 0, 64, 56, 1, 64, 0, 0)
    segment = struct.pack("<IIQQQQQQ", 1, 5, 0, base, base, 120 + len(code), 120 + len(code), 4096)
    return header + segment + code, entry


def discovered_entry(executable, directory):
    # Loading the stripped x64 image finds the direct-call targets first;
    # discovery publishes its unsized image entry only during the view request.
    code = bytearray(bytes.fromhex("4883ec08"))
    neighbors = [128 + index * 16 for index in range(8)]
    for target in neighbors:
        code += b"\xe8" + struct.pack("<i", target - len(code) - 5)
    code += bytes.fromhex("4883c408c3")
    for index, target in enumerate(neighbors):
        code += b"\xcc" * (target - len(code))
        code += b"\xb8" + struct.pack("<I", index + 1) + b"\xc3"
    data, entry = native_elf(False, 0x400000, code)
    binary = Path(directory) / "discovered-entry.elf"
    binary.write_bytes(data)
    for stage in ("c", "llvmc", "source", "low", "med", "high", "llvm", "cfg"):
        with patch.dict(os.environ, {"NEVERD_NATIVE_PHASES": "1"}):
            with Client(executable) as client:
                opened = client.call("open", {"path": str(binary), "read_only": True,
                                              "analysis": False, "warm": False})
                assert opened["status"] == "ok", opened
                assert opened["payload"]["function_count"] == len(neighbors), opened
                functions = client.call("functions")["payload"]["items"]
                assert hex(entry) not in {item["address"] for item in functions}, functions
                operation = "cfg" if stage == "cfg" else "decompile"
                reply = client.call(operation, {"address": hex(entry),
                                                "representation": stage, "limit": 2048})
                assert reply["status"] == "ok", reply
                if operation == "decompile":
                    assert reply["payload"]["address"] == hex(entry), reply
                    assert reply["payload"]["complete"] and reply["payload"]["text"], reply
                else:
                    assert reply["payload"]["entry"] == hex(entry), reply
                functions = client.call("functions")["payload"]["items"]
                assert {item["address"] for item in functions} == {
                    hex(entry), *(hex(entry + offset) for offset in neighbors)}, functions
        # Count real pipeline work rather than assert a machine-dependent time.
        # Probing neighboring owners used to analyze every nearby function and
        # then prepare the requested entry again.
        invocations = re.findall(
            rb"\[neverd-pipeline-stage\] invocation=(\d+) stage=decoder event=begin",
            client.logs)
        assert len(invocations) == 1, (stage, invocations, client.logs.decode())


def paged_view(client, entry, stage):
    text, rows, offset = "", [], 0
    while True:
        reply = client.call("decompile", {"address": hex(entry), "representation": stage,
                                           "offset": offset, "limit": 2})
        assert reply["status"] == "ok", reply
        page = reply["payload"]
        assert page["revision"] == reply["revision"] and page["project_id"] == reply["project_id"]
        text += page["text"]
        rows.extend(page["rows"])
        if page["complete"]:
            return text, rows
        assert page["next_offset"] > offset
        offset = page["next_offset"]


def fast_entry_page(page, entry, legacy):
    # SDK snapshots on either side of typed FAST headers report the same
    # engine_version. Select the contract explicitly, never from the output.
    header = "start()" if legacy else "uint32_t start()"
    assert page["text"].splitlines() == [
        f"// {hex(entry)}", header, "{", "    return 7;", "}"
    ], page
    assert page["mapping_status"] == "instruction_anchors", page
    assert [row["line"] for row in page["rows"]] == list(range(5)), page
    for row in page["rows"]:
        if row["line"] == 3:
            assert row["kind"] == "statement", row
            assert row["mapping_status"] == "instruction_anchor", row
            assert row["addresses"] == [hex(entry + 4), hex(entry)], row
        else:
            assert row["kind"] == "text" and row["mapping_status"] == "unmapped", row
            assert row["addresses"] == [], row


def fast_display_alias(executable, directory, legacy):
    data, entry = native_elf(True, 0x400000)
    binary = Path(directory) / "fast-display-alias.elf"
    binary.write_bytes(data)
    with Client(executable) as client:
        opened = client.call("open", {"path": str(binary), "read_only": True,
                                      "analysis": False, "warm": False})
        assert opened["status"] == "ok", opened
        assert opened["payload"]["function_count"] == 0, opened
        reply = client.call("decompile", {"address": hex(entry),
                                          "representation": "fast", "limit": 20})
        assert reply["status"] == "ok", reply
        page = reply["payload"]
        assert page["address"] == hex(entry) and page["complete"], page
        function = client.call("functions")["payload"]["items"][0]
        assert function["address"] == hex(entry) and function["name"] == "start", function
        assert function["engine_name"].startswith("sub_"), function
        if legacy:
            assert "\nstart(" in page["text"], page
        fast_entry_page(page, entry, legacy)
        assert hex(entry + 4) in {address for row in page["rows"]
                                   for address in row["addresses"]}, page


def fast_preview(executable, directory):
    data, entry = native_elf(False, 0x400000)
    binary = Path(directory) / "fast-preview.elf"
    binary.write_bytes(data)
    with Client(executable) as client:
        assert "fast_preview" in client.hello["capabilities"], client.hello
        opened = client.call("open", {"path": str(binary), "read_only": True,
                                      "analysis": False, "warm": False})
        assert opened["status"] == "ok", opened
        request = {"address": hex(entry), "representation": "fast", "limit": 20}
        for invalid in ({"bounded_fast": True}, {"function_only": True},
                        {"representation": "source"}, {"fast_preview": 1},
                        {"bounded_fast": "false"}, {"function_only": None}):
            reply = client.call("decompile", {**request, "fast_preview": True, **invalid})
            assert reply["error"]["code"] == "invalid_request", reply
        preview = client.call("decompile", {**request, "fast_preview": True})
        assert preview["status"] == "ok", preview
        page = preview["payload"]
        assert page["function_only"] is True and "return 7;" in page["text"], page
        miss = client.call("decompile", {**request, "bounded_fast": True})
        assert miss["error"]["code"] == "needs_full_fast_analysis", miss
        ordinary = client.call("decompile", request)
        assert ordinary["status"] == "ok", ordinary
        assert "function_only" not in ordinary["payload"], ordinary
        # The preview uses SDK names even when a listing already exists.
        # The program page still supplies its display alias and the same map.
        function = client.call("functions")["payload"]["items"][0]
        assert function["address"] == hex(entry), function
        assert function["engine_name"].startswith("sub_"), function
        assert function["name"] == "start", function
        assert function["engine_name"] + "()" in page["text"], page
        assert "start()" in ordinary["payload"]["text"], ordinary
        assert page["rows"] == ordinary["payload"]["rows"], page
        warm = client.call("decompile", {**request, "fast_preview": True})
        assert warm["status"] == "ok", warm
        assert warm["payload"]["text"] == page["text"], warm
        assert warm["payload"]["rows"] == page["rows"], warm


def fast_view_read_ahead(executable, directory, legacy):
    data, entry = native_elf(True, 0x400000)
    binary = Path(directory) / "fast-read-ahead.elf"
    binary.write_bytes(data)
    with Client(executable) as client:
        assert "prepare_fast_view" in client.hello["capabilities"], client.hello
        # Nothing is read ahead of an open.
        refused = client.call("prepare_fast_view")
        assert refused["status"] == "error", refused
        opened = client.call("open", {"path": str(binary), "read_only": True,
                                      "analysis": False, "warm": False})
        assert opened["status"] == "ok", opened
        for _ in range(2):
            prepared = client.call("prepare_fast_view")
            assert prepared["status"] == "ok", prepared
            assert prepared["payload"]["prepared"] is True, prepared
        # The page a client reads first, the bounded one, comes from it.
        reply = client.call("decompile", {"address": hex(entry), "representation": "fast",
                                          "limit": 20, "bounded_fast": True})
        assert reply["status"] == "ok", reply
        if legacy:
            assert "\nstart(" in reply["payload"]["text"], reply
        fast_entry_page(reply["payload"], entry, legacy)
        assert reply["payload"]["mapping_status"] == "instruction_anchors", reply


def run(executable, legacy=False):
    with tempfile.TemporaryDirectory(prefix="neverd-native-map-") as directory:
        for arm64, discover_first in ((False, False), (True, False),
                                      (False, True), (True, True)):
            client = Client(executable)
            try:
                data, entry = native_elf(arm64, 0xffff800000400000 if arm64 else 0x400000)
                binary = Path(directory) / ("arm64.elf" if arm64 else "x86.elf")
                binary.write_bytes(data)
                opened = client.call("open", {"path": str(binary), "read_only": True})
                assert opened["status"] == "ok"
                assert opened["analysis_state"] == "not_analyzed"
                assert opened["payload"]["function_count"] == 0
                if discover_first:
                    # The background index can discover entries before the
                    # pipeline knows their extents. Force that ordering rather
                    # than depending on the runner's scheduling speed.
                    references = client.call("xrefs", {"address": hex(entry),
                                                       "direction": "to"})
                    assert references["status"] == "ok", references
                decoded = client.call("disasm", {"address": hex(entry), "limit": 2})
                assert decoded["status"] == "ok", decoded
                instruction_addresses = {row["address"] for row in decoded["payload"]["items"]}
                for stage in ("low", "med", "high"):
                    full = client.call("decompile", {"address": hex(entry), "representation": stage, "limit": 2048})
                    assert full["status"] == "ok", full
                    assert full["analysis_state"] == "not_analyzed", full
                    result = full["payload"]
                    if result["mapping_status"] == "unavailable_engine_api":
                        print("SKIP: matching engine predates additive instruction mapping API")
                        return 77
                    assert result["mapping_status"] == "instruction_anchors", result
                    assert result["complete"]
                    mapped = [row for row in result["rows"] if row["addresses"]]
                    assert mapped, (stage, result)
                    assert all(set(row["addresses"]) <= instruction_addresses for row in mapped), (decoded, mapped)
                    assert all(address == address.lower() for row in mapped for address in row["addresses"])
                    text, rows = paged_view(client, entry, stage)
                    assert text == result["text"] and rows == result["rows"], (stage, result["text"], text)
                # Low above was the first request for an undiscovered entry.
                # Give Med the same cold context, starting with a small page:
                # preparing either IR may discover its workbench display name.
                with Client(executable) as cold:
                    fresh = cold.call("open", {"path": str(binary), "read_only": True})
                    assert fresh["status"] == "ok", fresh
                    assert fresh["payload"]["function_count"] == 0, fresh
                    text, rows = paged_view(cold, entry, "med")
                    reply = cold.call("decompile", {"address": hex(entry), "representation": "med", "limit": 2048})
                    assert reply["status"] == "ok", reply
                    full = reply["payload"]
                    assert text == full["text"] and rows == full["rows"], ("cold med", full["text"], text)
                # Function views prepare only their requested entry. The
                # explicit whole-image pipeline publishes complete analysis.
                analyzed = client.call("analyze")
                assert analyzed["status"] == "ok", analyzed
                assert analyzed["analysis_state"] == "complete", analyzed
                # The shared session publishes its discovered function to lists.
                functions = client.call("functions")
                assert functions["status"] == "ok", functions
                assert functions["revision"] != opened["revision"]
                assert functions["payload"]["total"] == 1, functions
                function = functions["payload"]["items"][0]
                assert function["address"] == hex(entry)
                assert function["size"] == (8 if arm64 else 6)
                for query in (function["name"], hex(entry + 1)):
                    resolved = client.call("resolve", {"query": query})
                    assert resolved["status"] == "ok", resolved
                    assert resolved["payload"]["function_address"] == hex(entry), {
                        "architecture": "arm64" if arm64 else "x86_64",
                        "discover_first": discover_first,
                        "query": query, "expected_function": function, "response": resolved,
                    }
                for stage in ("c", "llvmc"):
                    reply = client.call("decompile", {"address": hex(entry), "representation": stage, "limit": 2048})
                    assert reply["status"] == "ok", reply
                    assert reply["payload"]["mapping_status"] in ("library_regions", "instruction_anchors"), reply
                    assert reply["payload"]["library_regions"] == []
                    assert reply["payload"]["byte_offset"] == 0
                    result = reply["payload"]
                    if result["mapping_status"] == "instruction_anchors":
                        mapped = [row for row in result["rows"] if row["addresses"]]
                        assert mapped, result
                        assert all(set(row["addresses"]) <= instruction_addresses for row in mapped), result
                        returned = [row for row in mapped if "return" in row.get("code_anchor", "")]
                        assert returned, result
                        assert returned[0]["addresses"][0] == hex(entry + (4 if arm64 else 5)), result
                        # Paging and worker presentation edits preserve the exact anchors.
                        text, rows, offset = "", [], 0
                        while True:
                            page = client.call("decompile", {"address": hex(entry), "representation": stage,
                                                              "offset": offset, "limit": 2})["payload"]
                            text += page["text"]
                            rows.extend(page["rows"])
                            if page["complete"]:
                                break
                            offset = page["next_offset"]
                        assert text == result["text"] and rows == result["rows"]
                    else:
                        assert all(row["addresses"] == [] for row in result["rows"])
                for stage in ("llvm",):
                    reply = client.call("decompile", {"address": hex(entry), "representation": stage, "limit": 2})
                    assert reply["status"] == "ok", reply
                    assert reply["payload"]["mapping_status"] == "unsupported_representation"
                    assert reply["payload"]["rows"] == []
            finally:
                client.close()
        discovered_entry(executable, directory)
        fast_display_alias(executable, directory, legacy)
        fast_view_read_ahead(executable, directory, legacy)
        if not legacy:
            fast_preview(executable, directory)
        print("real native x86/AArch64: recovered function navigation, high-VA Low/Med/High instruction anchors, stable paged rows and explicit C/High/LLVM mapping status passed")
        return 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable")
    parser.add_argument("--legacy-fast", action="store_true",
                        help="require the untyped FAST header from an older external SDK")
    args = parser.parse_args()
    raise SystemExit(run(args.executable, args.legacy_fast))
