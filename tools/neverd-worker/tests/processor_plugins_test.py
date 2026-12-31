"""Run registered processor images through ordinary worker project/view operations."""

from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from transport_test import Client


# Independent third-party processor: two functions, a high logical base and
# transformed bytes with no physical file offset. No installed ISA is involved.
PAIR = """
from neverd_plugin import (
    Architecture, ArchitectureImage, ArchitecturePlugin, FunctionRange,
    Instruction, Plugin, PluginType, Register,
)
from neverd_plugin.architecture import const, op

WORD = Register("word", 0, 2)
ISA = Architecture("pair.be", (WORD,), byte_order="big")
BASE = 0xffff800012340000

def decode(data, pc):
    if len(data) < 2:
        raise ValueError("truncated pair")
    value = int.from_bytes(data[:2], "big")
    return Instruction(2, f"pair {value:#x}",
        (op("COPY", const(value, 2), out=WORD), op("RETURN")))

@Plugin(name="Pair", version="1.0.0", type=PluginType.PROCESSOR)
class Pair(ArchitecturePlugin):
    architectures = (ISA,)

    def probe(self, data):
        return ISA.name if data.startswith(b"PAIR") and len(data) == 8 else None

    def load(self, data, architecture):
        if self.probe(data) != ISA.name:
            raise ValueError("not a pair image")
        return ArchitectureImage(ISA, data[4:][::-1], decode, base=BASE, functions=(
            FunctionRange(BASE, BASE + 2, "pair_a"),
            FunctionRange(BASE + 2, BASE + 4, "pair_b")))
"""


@contextmanager
def worker(executable):
    client = Client(executable)
    try:
        yield client
    finally:
        client.close(timeout=30)
    assert b"unsupported arch for decoder" not in client.logs, client.logs


def ok(client, operation, **payload):
    reply = client.call(operation, payload, timeout=45)
    assert reply["status"] == "ok", (operation, reply)
    return reply["payload"]


def source(client, address):
    page = ok(client, "decompile", address=address, representation="source", limit=5)
    text = page["text"]
    rows = page["rows"]
    while not page["complete"]:
        page = ok(client, "decompile", address=address, representation="source",
                  offset=page["next_offset"], limit=5)
        text += page["text"]
        rows += page["rows"]
    assert all(index == row["line"] for index, row in enumerate(rows)), rows
    return text, {int(pc, 16) for row in rows for pc in row["addresses"]}


def main(executable, sdk, root):
    bundle = sdk.parents[1] / "plugins/architectures/zenella"
    plugin = bundle / "zenella.py"
    assert plugin.is_file() and (bundle / "decoder/zenella_core.py").is_file()
    tiny = root / "第三方 raw decoder.py"
    shutil.copyfile(sdk / "examples/tiny_arch.py", tiny)
    sample = root / "Zen 2.bin"
    subprocess.run([sys.executable, str(bundle / "architecture_demo.py"),
                    str(sample)], check=True)
    original = sample.read_bytes()
    registry = root / "trusted processors.json"
    os.environ["NEVERD_PROCESSOR_REGISTRY"] = str(registry)
    marker = root / "not-imported"
    adjacent = root / "zenella.py"
    adjacent.write_text(f"from pathlib import Path\nPath({str(marker)!r}).touch()\n",
                        encoding="utf-8")
    options = dict(loader="plugin", plugin="Zenella", processor="amd_zen2_ucode")
    with worker(executable) as owner:
        assert Path(owner.hello["bundled_processors"]["Zenella"]).samefile(plugin)
        rows = ok(owner, "identify", path=str(sample))["rows"]
        assert [row["processor"] for row in rows if row.get("plugin") == "Zenella"
                and not row.get("manual")] == [options["processor"]], rows
        assert not marker.exists() and not registry.exists()
        direct = root / "direct.bin"
        direct.write_bytes(original)
        assert ok(owner, "open", path=str(direct))["architecture"] == options["processor"]
        assert not registry.exists()
        previous = sdk / "examples/zenella.py"
        for override in (dict(bundled="Zenella"), dict(path=str(previous))):
            registry.write_text(json.dumps(dict(version=1, plugins=[
                dict(override, enabled=False)])), encoding="utf-8")
            rows = ok(owner, "identify", path=str(sample))["rows"]
            assert not any(row.get("plugin") == "Zenella" for row in rows), rows
            assert owner.call("open", dict(path=str(sample), **options))["status"] != "ok"
        registry.write_text(json.dumps(dict(version=1, plugins=[
            dict(bundled="Zenella", path=str(adjacent), enabled=True)])), encoding="utf-8")
        rows = ok(owner, "identify", path=str(sample))["rows"]
        assert not any(row.get("plugin") == "Zenella" for row in rows) and not marker.exists()
        registry.unlink()
        # No path from an RPC or a file beside the project is an installation.
        rejected = owner.call("open", dict(path=str(sample), plugin_path=str(adjacent), **options))
        assert rejected["status"] != "ok" and not marker.exists(), rejected
        pair = root / "pair.py"
        pair.write_text(PAIR, encoding="utf-8")
        registry.write_text(json.dumps(dict(version=1, plugins=[
            dict(path=str(file), enabled=file != adjacent)
            for file in (tiny, adjacent, previous, pair)])), encoding="utf-8")
        rows = ok(owner, "identify", path=str(sample))["rows"]
        chosen = next(row for row in rows if row["loadable"] and not row.get("manual")
                      and not row.get("by_name"))
        assert all(chosen.get(k) == v for k, v in options.items()), rows
        assert any(row.get("processor") == "tiny8" and row["manual"] for row in rows)
        assert sum(row.get("plugin") == "Zenella" for row in rows) == 4
        assert not any(row.get("loader") == "plugin" and not row["loadable"] for row in rows)
        meta = ok(owner, "open", path=str(sample), **options)
        assert meta["architecture"] == options["processor"] and meta["format"] == "Plugin", meta
        assert int(meta["entry_address"], 16) == 0x380 and meta["function_count"] == 64
        assert ".match_reg 43 " in meta["processor_reports"]["listing"]
        saved = json.loads((root / "Zen 2.bin.neverd/load.json").read_text(encoding="utf-8"))
        assert saved == dict(options, offset="0x0"), saved
        assert str(plugin) not in json.dumps(saved)
        functions = ok(owner, "functions", limit=2)["items"]
        assert functions[0]["name"] == "uc_1fc0", functions
        pc = "0x380"
        assert ok(owner, "bytes", address=pc, size=8)["data"] == original[0x380:0x388].hex()
        assert ok(owner, "bytes", address="0x8", size=2)["data"] == "0480"
        listing = ok(owner, "listing", address=pc, before=0, after=28)
        lines = "\n".join(line["text"] for line in listing["lines"])
        assert "mov.q" in lines and "rcx" in lines and "uc_1fc1" in lines, lines
        assert "uc_1fc0:" in lines and "Processor: amd_zen2_ucode" in lines, lines
        assert all(s not in lines for s in ("proc near", "use64", "use32", "endp")), lines
        graph = ok(owner, "cfg", address="0x390")
        assert len(graph["nodes"]) == 3 and len(graph["edges"]) == 2, graph
        nodes = {node["id"]: int(node["start"], 16) for node in graph["nodes"]}
        assert {(nodes[e["from"]], nodes[e["to"]], e["type"]) for e in graph["edges"]} == {
            (0x380, 0x398, "false"), (0x380, 0x3a4, "true")}, graph
        summary = ok(owner, "cfg_summary", address=pc)
        tile = ok(owner, "cfg_viewport", **dict(summary["bounds"], address=pc, scale=1,
                                               layout_revision=summary["layout_revision"]))
        assert len(tile["nodes"]) == 3, tile
        assert "mov.q" in json.dumps(tile), tile
        low = ok(owner, "decompile", address=pc, representation="low", limit=128)
        assert "COND_BR" in low["text"] and "0x390" in json.dumps(low["rows"]), low
        text, mapped = source(owner, pc)
        assert all(token in text for token in ("uc_1fc0(", "state->rcx", "0x2A",
                                                "if (", "0x55")), text
        assert mapped and mapped <= {0x380, 0x388, 0x390, 0x398, 0x3a0,
                                     0x3a4, 0x3ac, 0x3b4, 0x3bc, 0x3c4}, mapped
        assert "#include" not in text
        assert "uc_1fc1(" in source(owner, "0x3a4")[0]
        assert len(ok(owner, "cfg", address="0x3a4")["nodes"]) == 1
        assert "uc_1fc0(" in source(owner, pc)[0]
        snapshot = ok(owner, "analysis_snapshot")
        assert snapshot["open"]["processor"] == options["processor"]
        assert str(plugin) not in json.dumps(snapshot["open"])
        with worker(executable) as replica:
            render = dict(snapshot, call_summaries=True, prepare_views=True,
                          render_ahead=True, render_store="write")
            assert ok(replica, "analysis_restore", **render)["read_only"]
            assert source(replica, pc) == (text, mapped)
        assert sample.read_bytes() == original and not marker.exists()

    with worker(executable) as client:
        # Saved choices are sufficient to reopen, but never import a path.
        assert ok(client, "open", path=str(sample))["architecture"] == options["processor"]
        assert source(client, pc)[0] == text
        wrapped = root / "wrapped.bin"
        wrapped.write_bytes(b"prefix" + original)
        ok(client, "open", path=str(wrapped), offset="0x6", entry="0x3c8", **options)
        assert ok(client, "disasm", address="0x3c8", limit=1)["items"]
        refusal = client.call("decompile", {"address": "0x3c8", "representation": "source"})
        assert refusal["status"] != "ok" and "unknown opcode" in str(refusal), refusal
        # The independent raw ISA uses a valid zero PC; no fixed native enum.
        raw = root / "tiny.bin"
        raw.write_bytes(bytes.fromhex("10 29 20 01 ff cc"))
        tiny_options = dict(loader="plugin", plugin="Tiny8", processor="tiny8")
        assert ok(client, "open", path=str(raw), **tiny_options)["entry_address"] == "0x0"
        assert "state->acc" in source(client, "0x0")[0]
        assert len(ok(client, "cfg", address="0x0")["nodes"]) == 1
        # Ask before listing or lifting. The processor's linear decode alone
        # cannot establish that a function entry has no outgoing references.
        branch = root / "entry-branch.bin"
        branch.write_bytes(bytes.fromhex("30 03 ff ff"))  # jz 3; ret; ret
        ok(client, "open", path=str(branch), **tiny_options)
        outgoing = ok(client, "xrefs", address="0x0", direction="from")["items"]
        assert any(int(item["to"], 16) == 3 for item in outgoing), outgoing
        # A rejected instruction has no guessed width or semantics. Its
        # diagnostic must not erase an earlier, decodable prefix from the UI.
        broken = root / "truncated.bin"
        broken.write_bytes(bytes.fromhex("10 29 ab"))
        ok(client, "open", path=str(broken), **tiny_options)
        linear = ok(client, "listing", address="0x0", before=0, after=18)["lines"]
        instructions = [line["text"] for line in linear if line["kind"] == "insn"]
        assert len(instructions) == 1 and "mov" in instructions[0], linear
        assert any("unknown opcode 0xab" in line["text"] for line in linear), linear
        for operation, payload in (("disasm", dict(limit=3)),
                                   ("decompile", dict(representation="source"))):
            failed = client.call(operation, dict(address="0x0", **payload))
            assert failed["status"] != "ok", failed
            reason = failed["error"]["message"]
            assert "unknown opcode 0xab" in reason and "Traceback" not in reason, reason
            assert reason.count("0x2") == 1, reason
        dual = root / "dual.pair"
        dual.write_bytes(b"PAIR" + bytes.fromhex("cd ab 34 12"))
        mapped = ok(client, "open", path=str(dual))
        assert mapped["architecture"] == "pair.be" and mapped["function_count"] == 2, mapped
        base = int(mapped["entry_address"], 16)
        assert base == 0xffff800012340000
        assert ok(client, "bytes", address=hex(base), size=4)["data"] == "1234abcd"
        for offset, name, value in ((0, "pair_a", "0x1234"), (2, "pair_b", "0xABCD"),
                                    (0, "pair_a", "0x1234")):
            pc_here = base + offset
            body, addresses = source(client, hex(pc_here))
            assert name + "(" in body and value in body, body
            assert addresses == {pc_here}, addresses
            assert len(ok(client, "cfg", address=hex(pc_here))["nodes"]) == 1
        old_file = root / "legacy.bin"
        modern = root / "zen5.bin"
        for fixture, profile in ((old_file, "prezen"), (modern, "zen5")):
            subprocess.run([sys.executable, str(bundle / "architecture_demo.py"),
                            "--profile", profile, str(fixture)], check=True)
        legacy = ok(client, "open", path=str(old_file), loader="plugin",
                    processor="amd_prezen_ucode", plugin="Zenella")
        start = legacy["entry_address"]
        assert len(ok(client, "disasm", address=start, limit=4)["items"]) == 4
        # The page budget counts segment comments and both function headers.
        linear = ok(client, "listing", address=start, before=0, after=40)["lines"]
        assert [int(row["address"], 16) for row in linear if row["kind"] == "insn"] == [
            0x15000, 0x15008, 0x15010, 0x15018, 0x1501c, 0x15024, 0x1502c, 0x15034], linear
        assert legacy["function_count"] == 2
        assert ok(client, "bytes", address=start, size=8)["data"] == "010c000000000028"
        assert ok(client, "bytes", address="0x40", size=8)["data"] == "fef3ffffffffffaf"
        g = ok(client, "cfg", address=start)
        assert len(g["nodes"]) == 3 and len(g["edges"]) == 2, g
        assert {e["type"] for e in g["edges"]} == {"true", "false"}, g
        assert "uc_0c01" in json.dumps(g)
        refused = client.call("decompile", dict(address=start, representation="source"))
        assert refused["status"] != "ok" and "disassembly-only" in str(refused), refused
        modern_info = ok(client, "open", path=str(modern))
        assert modern_info["architecture"] == "amd_zen5_ucode"
        assert "flow-detail" in modern_info["processor_reports"]
        assert int(modern_info["entry_address"], 16) == 0x420
        assert "AMD_ZEN_REG_SUB" in json.dumps(ok(client, "disasm", address="0x420", limit=1))
        assert client.call("cfg", dict(address="0x420"))["status"] != "ok"
        custom = "amd_zen5_ucode:layout=exact,base=none"
        exact = ok(client, "open", path=str(modern), loader="plugin", plugin="Zenella",
                   processor=custom)
        assert int(exact["entry_address"], 16) == 0x418
        assert "patch base: none" in exact["processor_reports"]["flow-detail"]
        assert int(ok(client, "open", path=str(modern))["entry_address"], 16) == 0x418
        bad = root / "bad.project"
        bad.write_bytes(original)
        storage = root / "bad.project.neverd"
        storage.mkdir()
        (storage / "load.json").write_text(
            json.dumps(dict(options, path=str(adjacent))), encoding="utf-8")
        refused = client.call("open", {"path": str(bad)})
        assert refused["status"] != "ok" and not marker.exists(), refused
        # Saved native raw placement does not import even enabled processors.
        native = root / "native.bin"
        native.write_bytes(bytes.fromhex("90 c3"))
        ok(client, "open", path=str(native), loader="binary", processor="x86_64",
           base="0x1000")
        ok(client, "open", path=str(sample))
        registry.write_text(json.dumps(dict(version=1, plugins=[
            dict(path=str(adjacent), enabled=True)])), encoding="utf-8")
        assert ok(client, "open", path=str(native))["architecture"] == "x86_64"
        assert not marker.exists()
        registry.unlink()
        assert ok(client, "open", path=str(sample))["architecture"] == options["processor"]
        assert not marker.exists() and not registry.exists()
        # Saved third-party selections are not authorization to import scripts.
        refused = client.call("open", {"path": str(raw)})
        assert refused["status"] != "ok" and not marker.exists(), refused
    del os.environ["NEVERD_PROCESSOR_REGISTRY"]
    with worker(executable) as fresh:
        assert ok(fresh, "open", path=str(sample))["architecture"] == options["processor"]
        assert "uc_1fc0(" in source(fresh, "0x380")[0]


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="neverd processors ") as directory:
        main(sys.argv[1], Path(sys.argv[2]).resolve(), Path(directory))
