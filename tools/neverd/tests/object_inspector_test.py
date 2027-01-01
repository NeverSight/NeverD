#!/usr/bin/env python3
"""Check versioned records from the installed CLI, SDK and real worker."""

import ctypes
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile

def object_file(elf64=True, endian="<"):
    """An inert ELF object with a namespace-owned, non-allocated note."""
    header_size, section_size = (64, 64) if elf64 else (52, 40)
    offset = 0x100
    name_table = b"\0.shstrtab\0.note.neverd\0"
    descriptor = struct.pack(endian + "III", 7, 8, 1) + b"NeverD\0\0Original"
    int_format = "Q" if elf64 else "I"
    ident = b"\x7fELF" + bytes([2 if elf64 else 1, 1 if endian == "<" else 2, 1])
    header = struct.pack(
        endian + f"16sHHI3{int_format}I6H",
        ident, 1, (62 if endian == "<" else 21) if elf64 else 8, 1, 0, 0, offset, 0,
        header_size, 0, 0, section_size, 3, 1,
    )

    def section(name, kind, at, size, align):
        return struct.pack(
            endian + f"II4{int_format}II2{int_format}",
            name, kind, 0, 0, at, size, 0, 0, align, 0,
        )

    result = bytearray(offset)
    result[:len(header)] = header
    result[0x60:0x60 + len(name_table)] = name_table
    result[0x80:0x80 + len(descriptor)] = descriptor
    result += bytes(section_size)
    result += section(1, 3, 0x60, len(name_table), 1)
    result += section(11, 7, 0x80, len(descriptor), 4)
    return bytes(result) + b"trailing bytes"


def receive(pipe):
    length = pipe.read(4)
    if len(length) != 4:
        raise AssertionError("worker closed the protocol stream")
    return json.loads(pipe.read(struct.unpack(">I", length)[0]))


def compiler_artifact(footer):
    """Solidity's CBOR metadata field commits to a one-block UnixFS file."""
    metadata = '{"compiler":{"version":"0.8.30"},"language":"Solidity"}'
    data = metadata.encode()
    # UnixFS Data with Type=File, Data and filesize, wrapped in PBNode.Data.
    unixfs = bytes([8, 2, 18, len(data)]) + data + bytes([24, len(data)])
    digest = hashlib.sha256(bytes([10, len(unixfs)]) + unixfs).digest()
    cbor = bytes.fromhex("a1646970667358221220") + digest
    runtime = b"\x00" + (cbor + len(cbor).to_bytes(2, "big") if footer else b"")
    return dict(bytecode="0x600000", deployedBytecode="0x" + runtime.hex(),
                metadata=metadata, neverd_annotations={"label": "original"})


def gguf_with_trailer():
    def string(value):
        return struct.pack("<Q", len(value)) + value

    header = b"GGUF" + struct.pack("<IQQ", 3, 1, 1)
    header += string(b"tokenizer.chat_template") + struct.pack("<I", 8) + string(b"{{x}}")
    header += string(b"weight") + struct.pack("<IQIQ", 1, 2, 0, 0)
    header += bytes(-len(header) % 32)
    return header + struct.pack("<2f", 1, 2) + bytes(24) + b"UNREFERENCED"


def ar_archive(name, content):
    header = f"{name + '/':16}{0:<12}{0:<6}{0:<6}{644:<8}{len(content):<10}{chr(96)}\n"
    return b"!<arch>\n" + header.encode("ascii") + content + b"\n" * (len(content) % 2)


def coff_symbol_table(symbols):
    image = bytearray(struct.pack("<HHIIIHH", 0x8664, 1, 0, 60, len(symbols), 0, 0))
    image += b".text\0\0\0" + bytes(32)
    for name, value in symbols:
        image += struct.pack("<8sIhHBB", name, value, 1, 0, 2, 0)
    image += struct.pack("<I", 4)
    return image


def split_gguf():
    def metadata(name, kind, encoding):
        return struct.pack("<Q", len(name)) + name + struct.pack("<I", kind) + encoding
    values = [metadata(b"split.no", 2, struct.pack("<H", 0)),
              metadata(b"split.count", 2, struct.pack("<H", 2)),
              metadata(b"split.tensors.count", 5, struct.pack("<i", 2))]
    data = b"GGUF" + struct.pack("<IQQ", 3, 1, len(values)) + b"".join(values)
    data += struct.pack("<Q", 6) + b"weight" + struct.pack("<IQIQ", 1, 2, 0, 0)
    return data + bytes(-len(data) % 32) + bytes(8)


def java_class():
    def utf8(text):
        return struct.pack(">BH", 1, len(text)) + text
    data = struct.pack(">IHHH", 0xcafebabe, 0, 52, 8)
    data += utf8(b"Sample") + struct.pack(">BH", 7, 1)
    data += utf8(b"java/lang/Object") + struct.pack(">BH", 7, 3)
    data += utf8(b"answer") + utf8(b"()I") + utf8(b"Code")
    data += struct.pack(">7H", 0x21, 2, 4, 0, 0, 1, 0x9)
    data += struct.pack(">4HIHHI", 5, 6, 1, 7, 14, 1, 0, 2)
    return data + b"\x08\xac" + bytes(6)


class ObjectInspector(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)

    def cli(self, *args, code=0, umask=-1):
        request = subprocess.run(
            [CLI, *map(str, args)], capture_output=True, timeout=30, check=False,
            umask=umask if os.name == "posix" else -1,
        )
        self.assertEqual(request.returncode, code, (request.stderr, request.stdout))
        return json.loads(request.stdout)

    def sdk(self, source, request):
        library = ctypes.CDLL(LIBRARY)
        inspect = library.neverd_object_inspector_json_v1
        inspect.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_void_p, ctypes.c_void_p]
        inspect.restype = ctypes.c_void_p
        free = library.neverd_free_string
        free.argtypes = [ctypes.c_void_p]
        free.restype = None
        pointer = inspect(os.fsencode(source), json.dumps(request).encode(), None, None)
        self.assertTrue(pointer)
        try:
            return json.loads(ctypes.string_at(pointer))
        finally:
            free(pointer)

    def worker(self, source, options):
        with subprocess.Popen(
            [WORKERS[0]], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL
        ) as worker:
            try:
                hello = receive(worker.stdout)
                self.assertIn("object_inspect", hello["capabilities"])
                request = json.dumps({
                    "type": "request", "protocol_major": 1,
                    "request_id": "inspection", "operation": "object_inspect",
                    "payload": {"path": str(source), "options": options},
                }).encode()
                worker.stdin.write(struct.pack(">I", len(request)) + request)
                worker.stdin.flush()
                while True:
                    reply = receive(worker.stdout)
                    if reply.get("request_id") == "inspection" and reply["status"] != "progress":
                        self.assertEqual(reply["status"], "ok", reply)
                        self.assertNotEqual(reply["analysis_state"], "complete")
                        return reply["payload"]
            finally:
                worker.stdin.close()
                worker.wait(timeout=10)

    def test_entry_points_share_elf_field_and_coordinates(self):
        source = self.root / "offsets é.o"
        source.write_bytes(object_file(elf64=False, endian=">"))
        cli = self.cli("objdump", source, "--table=notes", "--json")
        expected = self.sdk(source, {"table": "notes"})
        self.assertEqual(cli, expected)
        if WORKERS:
            self.assertEqual(self.worker(source, {"table": "notes"}), expected)
        self.assertEqual(cli["summary"]["profile"], "elf32-be")
        self.assertEqual(cli["rows"][0]["encoding"],
                         [{"kind": "file", "start": "0x94", "size": "0x8"}])
        self.assertEqual(cli["rows"][0]["bytes"], b"Original".hex())

    def test_table_pages_agree_across_entry_points(self):
        for name, data, tables in [
            ("tables.o", object_file(), ["notes", "sections", "headers"]),
            ("weights.gguf", gguf_with_trailer(), ["packages", "tensors"]),
        ]:
            with self.subTest(name=name):
                source = self.root / name
                source.write_bytes(data)
                options = {"tables": tables, "limit": 1}
                report = self.sdk(source, options)
                self.assertEqual(report["status"], "ok")
                flags = [f"--table={table}" for table in tables]
                self.assertEqual(self.cli("objdump", source, *flags, "--limit=1",
                                          "--json"), report)
                if WORKERS:
                    self.assertEqual(self.worker(source, options), report)
                self.assertEqual([p["table"] for p in report["pages"]], tables)
                for page in report["pages"]:
                    single = self.sdk(source, {"table": page["table"], "limit": 1})
                    single.pop("summary")
                    single.pop("tables")
                    self.assertEqual(page, single)

    def test_unreal_prefix_evidence_is_shared_and_read_only(self):
        source = self.root / "versions.uasset"
        for words, expected in [
            ((-9, 864, 522, 1018, 0), ["5.7", "5.8", "5.9"]),
            ((-7, 864, 519, 0), ["4.26"]),
            ((-7, 864, 522, 0), ["4.26", "4.27"]),
            ((-9, 864, 522, 1018, 1), []),
            ((-9, 864, 522, 0, 0), []),
            ((868,), []),
        ]:
            with self.subTest(words=words):
                data = struct.pack("<I" + "i" * len(words), 0x9E2A83C1, *words)
                source.write_bytes(data.ljust(32, b"\0"))
                cli = self.cli("objdump", source, "--headers", "--json")
                self.assertEqual(cli, self.sdk(source, {"table": "headers"}))
                if WORKERS:
                    self.assertEqual(cli, self.worker(source, {"table": "headers"}))
                summary = cli["summary"]
                self.assertEqual(summary["format"], "unreal")
                self.assertNotIn("unreal_file", summary)
                evidence = summary["unreal_serialization"]
                labels = expected if summary["unreal_database"] else []
                self.assertEqual(evidence["candidates"], labels)
                self.assertEqual(evidence["status"], "ambiguous" if labels else "unknown")
                self.assertTrue(all(not row["editable"] and "copy_edit" not in row
                                    for row in cli["rows"]))
                if words[0] == -9:
                    row = next(r for r in cli["rows"] if r["id"] == "unreal.FileVersionUE5")
                    self.assertEqual(row["encoding"][0]["start"], "0x10")
        source.write_bytes(data[:7])
        error = self.cli("objdump", source, "--headers", "--json", code=2)
        self.assertEqual(error["diagnostic"]["code"], "malformed")

    def test_unreal_manifest_preserves_declared_version(self):
        source = self.root / "Build.version"
        build = dict(MajorVersion=5, MinorVersion=9, PatchVersion=0, Changelist=0, BranchName="UE5")
        source.write_text(json.dumps(build), encoding="utf-8")
        cli = self.cli("objdump", source, "--headers", "--json")
        self.assertEqual(cli, self.sdk(source, {"table": "headers"}))
        declared = cli["summary"]["unreal_build"]
        self.assertEqual(declared["version"], "5.9.0")
        self.assertIsNone(declared["changelist"])
        self.assertNotIn("unreal_file", cli["summary"])
        build["Changelist"] = -1
        source.write_text(json.dumps(build), encoding="utf-8")
        self.assertEqual(self.sdk(source, {})["diagnostic"]["code"], "malformed")

    def test_native_symbol_pages_keep_sort_ties_and_validate_off_page_names(self):
        source = self.root / "symbols.obj"
        symbols = [(b"probe0", 0x400), (b"probe1", 0xf), (b"probe2", 0xf),
                   (b"probe3", 0x100), (b"other", 0x200)]
        image = coff_symbol_table(symbols)
        source.write_bytes(image)

        page = self.cli("objdump", source, "--symbols", "--limit=1", "--offset=2", "--json")
        self.assertEqual(page["total"], len(symbols))
        self.assertEqual([row["id"] for row in page["rows"]], ["coff.symbol.2"])

        sorted_page = self.cli(
            "objdump", source, "--symbols", "--filter=PROBE", "--range=file:0x4e:0x48",
            "--sort=value", "--descending", "--limit=1", "--offset=1", "--json",
        )
        self.assertEqual(sorted_page["total"], 3)
        row, = sorted_page["rows"]
        self.assertEqual(row["id"], "coff.symbol.1")
        self.assertEqual(row["encoding"], [{"kind": "file", "start": "0x4e", "size": "0x12"}])
        self.assertEqual(row["bytes"], image[78:96].hex())

        for term, expected in [("F.SYMBOL.1", "coff.symbol.1"),
                               ("0X10", "coff.symbol.3")]:
            match = self.cli("objdump", source, "--symbols", f"--filter={term}", "--json")
            self.assertEqual([row["id"] for row in match["rows"]], [expected])

        for term in ("SyMbOl.", "0X"):
            whole_table = self.cli("objdump", source, "--symbols", f"--filter={term}",
                                   "--limit=1", "--offset=2", "--json")
            self.assertEqual(whole_table, page)
        for selector in ({"field": "coff.symbol.3"},
                         {"range": {"kind": "file", "start": "0x4e", "size": "0x12"}}):
            filtered = self.sdk(source, {"table": "symbols", "search": "0X", **selector,
                                         "offset": 1, "limit": 1})
            self.assertEqual(filtered["total"], 1)
            self.assertEqual(filtered["rows"], [])

        struct.pack_into("<II", image, 60 + 4 * 18, 0, 100)
        source.write_bytes(image)
        bad = self.cli("objdump", source, "--symbols", "--limit=1", "--json", code=2)
        self.assertEqual(bad["diagnostic"]["code"], "malformed")

    def test_numbered_symbol_filter_still_matches_a_full_substring(self):
        source = self.root / "symbols.obj"
        symbols = [(b"xxPgrP9a", 1), (b"Grp9", 2), (b"gr", 3), (b"grp8", 4),
                   (b"xxx9", 5), (b"9999grP9", 6)]
        source.write_bytes(coff_symbol_table(symbols))
        for term, indices in [("gRp", [0, 1, 3, 5]), ("GRP9", [0, 1, 5]),
                              ("grP90", []), ("longer-than-any-name9", [])]:
            with self.subTest(term=term):
                report = self.sdk(source, {"table": "symbols", "search": term})
                self.assertEqual(report["total"], len(indices))
                self.assertEqual([row["id"] for row in report["rows"]],
                                 [f"coff.symbol.{i}" for i in indices])

    def test_sorted_symbol_pages_preserve_lexical_ids_across_ties(self):
        symbols = [(b"zulu", 255), (b"echo", 16), (b"eChO", 16), (b"delta", 1),
                   (b"DELTA", 256), (b"bravo", 9), (b"Bravo", 256), (b"alpha", 9),
                   (b"ALpHa", 1), (b"Echo", 16), (b"ECHO", 16), (b"Alpha", 256)]
        source = self.root / "sorted.obj"
        source.write_bytes(coff_symbol_table(symbols))
        orders = {
            ("name", False): [11, 7, 8, 5, 6, 3, 4, 1, 10, 2, 9, 0],
            ("name", True): [0, 1, 10, 2, 9, 3, 4, 5, 6, 11, 7, 8],
            ("value", False): [3, 8, 5, 7, 1, 10, 2, 9, 0, 11, 4, 6],
            ("value", True): [11, 4, 6, 0, 1, 10, 2, 9, 5, 7, 3, 8],
            ("id", False): [0, 1, 10, 11, 2, 3, 4, 5, 6, 7, 8, 9],
            ("id", True): [9, 8, 7, 6, 5, 4, 3, 2, 11, 10, 1, 0],
        }
        for (sort, descending), order in orders.items():
            for offset, limit in [(0, 3), (3, 4), (7, 3), (10, 4), (12, 2)]:
                with self.subTest(sort=sort, descending=descending, offset=offset, limit=limit):
                    page = self.sdk(source, {"table": "symbols", "sort": sort,
                                             "descending": descending, "offset": offset, "limit": limit})
                    self.assertEqual(page["total"], len(symbols))
                    self.assertEqual([row["id"] for row in page["rows"]],
                                     [f"coff.symbol.{i}" for i in order[offset:offset + limit]])

    def test_plan_is_bound_and_exports_a_new_copy(self):
        source = self.root / "note.o"
        original = object_file()
        source.write_bytes(original)
        plan = self.cli("objedit", source, "--new-plan")["plan"]
        row = self.cli("objdump", source, "--table=notes", "--json")["rows"][0]
        plan["operations"].append({
            "field": row["id"], "old_bytes": row["bytes"], "new_bytes": b"Revised!".hex()
        })
        plan_file = self.root / "edits.json"
        plan_file.write_text(json.dumps(plan))
        dest = self.root / "copy.o"
        preview = self.cli("objedit", source, "--plan", plan_file)
        self.assertFalse(dest.exists())
        receipt = self.cli("objedit", source, "--plan", plan_file, "--apply", "-o", dest)
        self.assertTrue(receipt["published"])
        self.assertEqual(preview["changes"], receipt["changes"])
        self.assertEqual(dest.read_bytes(), original[:0x94] + b"Revised!" + original[0x9c:])
        # Windows can deny reopening a delete-pending temporary file.
        # On POSIX deny new reads without taking access from the open handle.
        other = self.root / "masked-copy.o"
        checked = self.cli("objedit", source, "--plan", plan_file, "--apply",
                           "-o", other, umask=0o444)
        self.assertEqual(checked["output_sha256"], receipt["output_sha256"])
        self.assertEqual(other.read_bytes(), dest.read_bytes())
        self.assertEqual(hashlib.sha256(source.read_bytes()).hexdigest(), plan["sha256"])
        rejected = self.cli("objedit", source, "--plan", plan_file, "--apply", "-o", dest, code=2)
        self.assertEqual(rejected["diagnostic"]["code"], "destination_exists")

    def test_evm_annotation_preserves_both_code_arrays_and_commitment(self):
        for trailer in (True, False):
            with self.subTest(trailer=trailer):
                source = self.root / f"contract-{trailer}.json"
                artifact = compiler_artifact(trailer)
                source.write_text(json.dumps(artifact))
                options = ("--input-kind=evm", "--profile=compiler-json")
                report = self.cli("objdump", source, *options, "--table=regions", "--json")
                invariant = report["summary"]["evm_invariants"]
                self.assertEqual([row["region"] for row in invariant], ["creation", "runtime"])
                self.assertEqual(invariant[1]["commitment"], "verified" if trailer else "absent")
                physical = report["rows"][1]["target"][0]
                at = int(physical["start"], 0)
                size = int(physical["size"], 0)
                self.assertEqual(source.read_text()[at:at+size], artifact["deployedBytecode"][2:])
                plan = self.cli("objedit", source, *options, "--new-plan")["plan"]
                plan_file = self.root / "evm-plan.json"
                plan["operations"] = [{"field": "evm.annotation.label",
                                       "old_bytes": b"original".hex(),
                                       "new_bytes": b"renamed!".hex()}]
                plan_file.write_text(json.dumps(plan))
                destination = self.root / f"verified-{trailer}.json"
                result = self.cli("objedit", source, "--plan", plan_file, "--apply", "-o", destination)
                self.assertEqual(result["summary"]["evm_invariants"], invariant)
                revised = json.loads(destination.read_text())
                self.assertEqual(revised["bytecode"], artifact["bytecode"])
                self.assertEqual(revised["deployedBytecode"], artifact["deployedBytecode"])
                self.assertEqual(revised["metadata"], artifact["metadata"])
                plan["operations"][0]["field"] = "evm.runtime.metadata"
                plan_file.write_text(json.dumps(plan))
                rejected = self.cli("objedit", source, "--plan", plan_file, code=2)
                self.assertEqual(rejected["diagnostic"]["code"], "read_only")

    def test_gguf_empty_copy_and_layout_reconstruction(self):
        source = self.root / "weights.gguf"
        data = gguf_with_trailer()
        source.write_bytes(data)
        tensor = self.cli("objdump", source, "--table=tensors", "--json")
        self.assertEqual(tensor["summary"]["tensor_payload_bytes_read"], 0)
        self.assertEqual(tensor["rows"][0]["evidence"]["shape"], [2])
        if WORKERS:
            self.assertEqual(self.worker(source, {"table": "tensors"}), tensor)
        plan = self.cli("objedit", source, "--new-plan")["plan"]
        plan_file = self.root / "plan.json"
        plan_file.write_text(json.dumps(plan))
        copy = self.root / "copy.gguf"
        self.cli("objedit", source, "--plan", plan_file, "--apply", "-o", copy)
        self.assertEqual(copy.read_bytes(), data)
        plan["mode"] = "gguf_reconstruction"
        plan["policy"] = {"template_policy": "keep"}
        plan_file.write_text(json.dumps(plan))
        preview = self.cli("objedit", source, "--plan", plan_file)
        self.assertTrue(preview["audit"]["input_unreferenced_ranges"])
        destination = self.root / "rebuilt.gguf"
        rebuilt = self.cli("objedit", source, "--plan", plan_file, "--apply", "-o", destination)
        self.assertEqual(rebuilt["audit"]["output_bytes"], preview["audit"]["output_bytes"])
        self.assertFalse(destination.read_bytes().endswith(b"UNREFERENCED"))
        self.assertEqual(rebuilt["audit"]["tensors"][0]["sha256"],
                         hashlib.sha256(struct.pack("<2f", 1, 2)).hexdigest())
        self.assertEqual(source.read_bytes(), data)

    def test_stored_archive_and_mobile_member_coordinates(self):
        payload = object_file()
        archive = self.root / "package.a"
        archive.write_bytes(ar_archive("sample.o", payload))
        members = self.cli("objdump", archive, "--table=members", "--json")
        self.assertEqual(members["rows"][0]["encoding"][0]["start"], "0x44")
        report = self.cli("objdump", archive, "--member=sample.o", "--table=notes", "--json")
        self.assertEqual(report["rows"][0]["encoding"],
                         [{"kind": "file", "start": "0xd8", "size": "0x8"},
                          {"kind": "member", "start": "0x94", "size": "0x8"}])
        self.assertFalse(report["rows"][0]["editable"])
        relative = self.cli("objdump", archive, "--member=sample.o", "--table=notes",
                            "--range=member:0x94:1", "--json")
        self.assertEqual(relative["rows"], report["rows"])
        destination = self.root / "extracted.o"
        self.cli("objdump", archive, "--member=0", "--extract", "-o", destination)
        self.assertEqual(destination.read_bytes(), payload)
        other = self.root / "masked-member.o"
        self.cli("objdump", archive, "--member=0", "--extract", "-o", other, umask=0o444)
        other.chmod(0o600)
        self.assertEqual(other.read_bytes(), payload)
        for method, kind in [(zipfile.ZIP_STORED, "file"), (zipfile.ZIP_DEFLATED, "decoded")]:
            with self.subTest(method=method):
                ipa = self.root / f"local-{method}.ipa"
                member = "Payload/Fixture.app/Fixture"
                with zipfile.ZipFile(ipa, "w", compression=method) as bundle:
                    bundle.writestr(member, payload)
                table = self.cli("objdump", ipa, f"--member={member}", "--headers", "--json")
                locations = table["rows"][0]["encoding"]
                self.assertEqual(kind, "file" if any(x["kind"] == "file" for x in locations)
                                 else locations[0]["kind"])
                self.assertFalse(table["rows"][0]["editable"])
                dest = self.root / f"member-{method}.o"
                self.cli("objdump", ipa, f"--member={member}", "--extract", "-o", dest)
                self.assertEqual(dest.read_bytes(), payload)
                if WORKERS:
                    self.assertEqual(self.worker(ipa, {"member": member, "table": "headers"}), table)

    def web_profile_available(self, profile):
        return any(row["profile"] == profile and row["inspect"]
                   for row in self.cli("objdump", "--capabilities")["capabilities"])

    def test_node_sea_reads_explicit_serialized_ranges(self):
        profile = "node-sea-22.15.0-blob-le64-v1"
        if not self.web_profile_available(profile):
            self.skipTest("Offline Web is disabled")
        source = self.root / "preparation.bin"
        name = b"entry.cjs"
        code = b"module.exports = 42;"
        original = struct.pack("<IIQ", 0x143da20, 0, len(name)) + name
        original += struct.pack("<Q", len(code)) + code
        source.write_bytes(original)
        evidence = self.cli("objdump", source, "--input-kind=web", f"--profile={profile}",
                            "--table=records", "--json")
        js, = [row for row in evidence["rows"]
               if row["evidence"]["kind"] == "javascript_storage"]
        location, = js["target"]
        self.assertEqual(location["kind"], "file")
        start, size = int(location["start"], 16), int(location["size"], 16)
        self.assertEqual(original[start:start + size], code)
        if WORKERS:
            request = {"input_kind": "web", "profile": profile, "table": "records"}
            self.assertEqual(self.worker(source, request), evidence)

    def test_web_reuses_verified_source_rewrite(self):
        if not self.web_profile_available("direct-js"):
            self.skipTest("Offline JavaScript is disabled")
        source = self.root / "example.js"
        original = b"const result = 1 + 2;\n"
        source.write_bytes(original)
        records = self.cli("objdump", source, "--table=records", "--json")
        self.assertGreater(records["total"], 1)
        if WORKERS:
            self.assertEqual(self.worker(source, {"table": "records"}), records)
        plan = self.cli("objedit", source, "--new-plan")["plan"]
        plan_path = self.root / "source-plan.json"
        plan_path.write_text(json.dumps(plan), encoding="ascii")
        preview = self.cli("objedit", source, "--plan", plan_path)
        self.assertFalse(preview["published"])
        if WORKERS:
            self.assertEqual(self.worker(source, {"action": "preview", "plan": plan}), preview)
        destination = self.root / "rewrite"
        result = self.cli("objedit", source, "--plan", plan_path, "--apply", "-o", destination)
        self.assertEqual(result["changes"], preview["changes"])
        self.assertEqual(result["changes"][0]["range"], {"kind": "file", "start": "0xf", "size": "0x5"})
        candidate = (destination / "candidate.js").read_bytes()
        self.assertEqual(candidate, b"const result = (3);\n")
        self.assertEqual((destination / "original.js").read_bytes(), original)
        self.assertEqual(source.read_bytes(), original)

    def test_long_gguf_replacement_and_split_refusal(self):
        source = self.root / "weights.gguf"
        source.write_bytes(gguf_with_trailer())
        plan = self.cli("objedit", source, "--new-plan")["plan"]
        plan["mode"] = "gguf_reconstruction"
        plan["policy"] = {"template_policy": "replace", "template_text": "new text " * 30}
        plan_file = self.root / "replace.json"
        plan_file.write_text(json.dumps(plan), encoding="ascii")
        preview = self.cli("objedit", source, "--plan", plan_file)
        self.assertTrue(any("range" in row and "output_range" in row
                            for row in preview["changes"]))
        destination = self.root / "new.gguf"
        exported = self.cli("objedit", source, "--plan", plan_file, "--apply", "-o", destination)
        self.assertEqual(exported["audit"]["tensors"][0]["sha256"],
                         hashlib.sha256(struct.pack("<2f", 1, 2)).hexdigest())
        self.assertGreater(destination.stat().st_size, source.stat().st_size)
        incomplete = self.root / "fixture-00001-of-00002.gguf"
        incomplete.write_bytes(split_gguf())
        report = self.cli("objdump", incomplete, "--table=members", "--json")
        self.assertIn("fixture-00002-of-00002.gguf", json.dumps(report))
        refused = self.cli("objedit", incomplete, "--new-plan", code=2)
        self.assertEqual(refused["diagnostic"]["code"], "read_only")

    def test_jvm_class_and_jar_keep_distinct_code_coordinates(self):
        code = java_class()
        source = self.root / "Sample.class"
        source.write_bytes(code)
        jar = self.root / "Sample.jar"
        with zipfile.ZipFile(jar, "w", compression=zipfile.ZIP_DEFLATED) as bundle:
            bundle.writestr("Sample.class", code)
        for path, address_space in [(source, "file"), (jar, "decoded")]:
            table = self.cli("objdump", path, "--table=code", "--json")
            row, = table["rows"]
            coords, = row["target"]
            self.assertEqual(coords["kind"], address_space)
            at = int(coords["start"], 16)
            self.assertEqual(code[at:at + int(coords["size"], 16)], b"\x08\xac")
            if WORKERS:
                self.assertEqual(self.worker(path, {"table": "code"}), table)

    def test_android_smali_uses_shared_static_reader(self):
        source = self.root / "Sample.smali"
        source.write_text(
            ".class public LSample;\n.super Ljava/lang/Object;\n"
            ".method public static answer()I\n.registers 1\n"
            "const/4 v0, 2\nreturn v0\n.end method\n", encoding="ascii")
        table = self.cli("objdump", source, "--table=code", "--json")
        row, = table["rows"]
        self.assertIn("answer", row["name"])
        if WORKERS:
            self.assertEqual(self.worker(source, {"table": "code"}), table)

    def test_existing_source_readers_use_object_inspector(self):
        for extension, data in [(".py", b"answer = 42\n"), (".lua", b"return 42\n")]:
            with self.subTest(extension=extension):
                source = self.root / ("sample" + extension)
                source.write_bytes(data)
                report = self.cli("objdump", source, "--table=code", "--json")
                self.assertTrue(report["rows"])
                member = report["rows"][0]["evidence"]["extract_member"]
                destination = self.root / ("copied" + extension)
                self.cli("objdump", source, f"--member={member}", "--extract", "-o", destination)
                self.assertEqual(destination.read_bytes(), data)
                if WORKERS:
                    self.assertEqual(self.worker(source, {"table": "code"}), report)

    def test_matrix_has_distinct_artifact_families(self):
        cli = self.cli("objdump", "--capabilities")
        self.assertEqual(cli, self.sdk(self.root, {"action": "capabilities"}))
        for family in {"native", "evm", "sbf", "web", "model", "jvm", "python", "lua",
                       "android", "ios"}:
            self.assertTrue(any(row["input_kind"] == family for row in cli["capabilities"]))


if __name__ == "__main__":
    CLI, LIBRARY, *WORKERS = sys.argv[1:]
    sys.argv[1:] = []
    unittest.main()
