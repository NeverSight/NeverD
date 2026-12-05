#!/usr/bin/env python3
"""Exercise arm64 Linux patchable control flow through the CFG and both C routes."""

import argparse
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile


NOP, BTI, RET, DSB = 0xD503201F, 0xD503245F, 0xD65F03C0, 0xD5033F9F
CVAC, CVAP, ADD = 0xD50B7A20, 0xD50B7C20, 0x8B010000


def branch(site, target):
    return 0x14000000 | (((target - site) // 4) & 0x3FFFFFF)


def make_image(start, *, magic=True, overlap=False, bad_index=False, percpu=False):
    """Write a flat Image with base-relative kallsyms and linked alt_instr records."""
    data = bytearray(start + 0x180)
    if magic:
        struct.pack_into("<I", data, 0x38, 0x644D5241)

    def words(offset, *instructions):
        struct.pack_into("<" + "I" * len(instructions), data, offset, *instructions)

    entry, fallback, owner = start, start + 4, start + 0x20
    number, switch, dispatch = start + 0x40, start + 0x60, start + 0x80
    table, replacement = start + 0x100, start + 0xC0
    words(entry, BTI, BTI, CVAC, ADD, DSB, RET)
    words(owner, BTI, branch(owner + 4, fallback), CVAP, ADD, DSB, RET)
    # Identical register and cache effects with a different, value-producing ABI.
    words(number, BTI, CVAC, ADD, DSB, RET)
    words(switch, BTI, NOP, 0xD2800220, RET, 0xD28003A0, RET)  # 17 / 29
    words(dispatch, BTI, NOP, 0xD28003A0, RET)
    crc, software = start + 0xA0, start + 0xB0
    words(crc, BTI, branch(crc + 4, software), 0x0B020000, RET)  # add w0, w0, w2
    words(software, BTI, 0xD360FC42, 0x0B020000, RET)  # use length bits 63:32
    words(replacement, NOP, branch(replacement + 4, switch + 16),
          branch(replacement + 8, number), NOP)
    records = [(owner + 4, replacement, 37), (switch + 4, replacement + 4, 9),
               (dispatch + 4, replacement + 8, 13), (crc + 4, replacement + 12, 11)]
    if overlap:
        records.append(records[0])
    for i, (site, repl, feature) in enumerate(records):
        field = table + 12 * i
        struct.pack_into("<iiHBB", data, field, site - field, repl - (field + 4),
                         feature, 4, 4)

    symbols = [(0, "T_text"), (entry, "t__dma_clean_area"),
               (fallback, "T__clean_dcache_area_poc"),
               (fallback, "T__pi___clean_dcache_area_poc"),
               (owner, "T__clean_dcache_area_pop"), (number, "Treturn_cursor"),
               (switch, "Tchoose_number"), (dispatch, "Tdispatch_number"),
               (crc, "Tcrc32_le"), (software, "Wcrc32_le_base"),
               (table, "R__alt_instructions"),
               (table + 12 * len(records), "R__alt_instructions_end")]

    def align():
        data.extend(bytes(-len(data) % 8))

    if percpu:
        symbols[1:1] = [(0, f"talias{i}") for i in range(256)]
        symbols.insert(0, (0x40, "Apercpu_slot"))
    align()
    for offset, name in symbols:
        encoded = ~offset & 0xFFFFFFFF if percpu and name[0] != "A" else offset
        data.extend(struct.pack("<I", encoded))
    align()
    data.extend(struct.pack("<QQ", 0xFFFF800012000000, len(symbols)))
    names = len(data)
    markers = []
    for i, (_, name) in enumerate(symbols):
        if i % 256 == 0:
            markers.append(len(data) - names)
        data.extend(bytes([len(name)]) + name.encode())
    align()
    data.extend(struct.pack(f"<{len(markers)}I", *markers))
    align()
    offsets, dictionary = [], bytearray()
    for i in range(256):
        offsets.append(len(dictionary))
        dictionary.extend(bytes([i]) if i else b"")
        dictionary.append(0)
    data.extend(dictionary)
    align()
    if bad_index:
        offsets[82] = offsets[81]
    data.extend(struct.pack("<256H", *offsets))
    return data


def linked_elf(data, start, base, *, merge_table=False):
    """Map the same instructions in ET_EXEC, with linker bounds and ELF symbols."""
    text_offset, table, table_size = 0x1000, start + 0x100, 4 * 12
    image = bytearray(text_offset)
    image.extend(data[:table + table_size])
    names, section_names = bytearray(b"\0"), bytearray(b"\0")
    section_headers = [bytes(64)]

    def section(name, kind, flags, addr, offset, size, link=0, info=0, align=1, entsize=0):
        index = len(section_names)
        section_names.extend(name.encode() + b"\0")
        section_headers.append(struct.pack("<IIQQQQIIQQ", index, kind, flags, addr,
                                           offset, size, link, info, align, entsize))

    section(".text", 1, 6, base, text_offset, table, align=4)
    section(".init.rodata" if merge_table else ".altinstructions", 1, 2,
            base + table, text_offset + table, table_size, align=4)
    symbols = bytearray(24)
    for name, info, shndx, offset, size in [
        ("_text", 0x10, 1, 0, 0),
        ("__dma_clean_area", 0x12, 1, start, 4),
        ("__clean_dcache_area_poc", 0x12, 1, start + 4, 20),
        ("__clean_dcache_area_pop", 0x12, 1, start + 0x20, 24),
        ("return_cursor", 0x12, 1, start + 0x40, 20),
        ("choose_number", 0x12, 1, start + 0x60, 24),
        ("dispatch_number", 0x12, 1, start + 0x80, 16),
        ("crc32_le", 0x12, 1, start + 0xA0, 16),
        ("crc32_le_base", 0x12, 1, start + 0xB0, 16),
        ("__alt_instructions", 0x10, 2, table, 0),
        ("__alt_instructions_end", 0x10, 2, table + table_size, 0),
    ]:
        symbols.extend(struct.pack("<IBBHQQ", len(names), info, 0, shndx,
                                   base + offset, size))
        names.extend(name.encode() + b"\0")
    image.extend(bytes(-len(image) % 8))
    section(".symtab", 2, 0, 0, len(image), len(symbols), 4, 1, 8, 24)
    image.extend(symbols)
    section(".strtab", 3, 0, 0, len(image), len(names))
    image.extend(names)
    section(".shstrtab", 3, 0, 0, len(image), len(section_names) + len(".shstrtab") + 1)
    image.extend(section_names)
    image.extend(bytes(-len(image) % 8))
    shoff = len(image)
    image.extend(b"".join(section_headers))
    ident = b"\x7fELF\x02\x01\x01" + bytes(9)
    struct.pack_into("<16sHHIQQQIHHHHHH", image, 0, ident, 2, 183, 1, base + start,
                     64, shoff, 0, 64, 56, 1, 64, len(section_headers), 5)
    struct.pack_into("<IIQQQQQQ", image, 64, 1, 5, text_offset, base, base,
                     table + table_size, table + table_size, 0x1000)
    return image


def check(neverd, folder, start, base, *, elf=False):
    path = folder / ("vmlinux" if elf else "Image")
    data = make_image(start, percpu=bool(base))
    if elf:
        path.write_bytes(linked_elf(data, start, base, merge_table=base > 0x100000))
        common = []
    else:
        path.write_bytes(data)
        common = ["--loader=binary", "--processor=aarch64",
                  f"--load-base={base:#x}"]

    def command(action, offset, *options):
        proc = subprocess.run([neverd, action, str(path), *common, f"--func={base + offset:#x}",
                               *options], capture_output=True, text=True)
        if proc.returncode:
            raise AssertionError(f"{proc.args}\n{proc.stdout}\n{proc.stderr}")
        return proc.stdout

    def source(offset, route, *options):
        out = folder / "out.c"
        command("decompile", offset, *route, *options, "-o", str(out))
        return out.read_text()

    owner, number, switch = start + 0x20, start + 0x40, start + 0x60
    graph = json.loads(command("cfg", owner, "--json"))
    assert int(graph["entry"], 16) == base + owner
    blocks = {int(n["start"], 16): n for n in graph["nodes"]}
    edges = {(e["from"], e["to"]) for e in graph["edges"]}
    head = blocks[base + owner]["id"]
    assert (head, blocks[base + owner + 8]["id"]) in edges, graph
    assert (head, blocks[base + start + 4]["id"]) in edges, graph
    assert any(int(n["end"], 16) == base + owner + 24 for n in blocks.values()), graph
    assert all(int(n["end"], 16) <= base + owner + 24 for n in blocks.values()), graph

    # The byte-level call tree follows separately owned BTI fallthroughs and
    # external targets reached only by the installed replacement instruction.
    for caller, callee in ((start, start + 4), (owner, start + 4),
                           (start + 0x80, number)):
        tree = json.loads(command("calltree", caller, "--json"))
        assert base + callee in {int(a, 16) for a in tree["bottom_up"]}, tree
    unit = source(start, [], "--callees")
    assert re.search(r"^void (?:__pi_)?__clean_dcache_area_poc\([^;\n]*\) \{", unit, re.M), unit

    for route in ([], ["--llvm"]):
        wrapper = source(start, route)
        assert re.search(r"\bvoid\s+__dma_clean_area\s*\(", wrapper), wrapper
        assert not re.search(r"\breturn\s+[^;]+;", wrapper), wrapper
        # The default arm is a tail call into a separately owned body.
        body = source(owner, route)
        for effect in ("__clean_dcache_area_poc", "dc cvap", "__alternative_applied", "dsb"):
            assert effect in body.lower(), body
        for caller in (wrapper, body):
            assert re.search(r"^(?:extern\s+)?void\s+(?:__pi_)?__clean_dcache_area_poc\s*\(",
                             caller, re.M), caller
            assert re.search(r"^\s*(?:__pi_)?__clean_dcache_area_poc\([^,;\n]+,[^;\n]+\);",
                             caller, re.M), caller
        fallback = source(start + 4, route)
        assert "dc cvac" in fallback and "dsb" in fallback.lower(), fallback
        assert not re.search(r"\breturn\s+[^;]+;", fallback), fallback
        assert re.search(r'"i"\(\s*(?:37|0x25)[uUlL]*\s*\)', body, re.I), body
        assert re.search(r"\bvoid\s+__clean_dcache_area_pop\s*\(", body), body
        assert not re.search(r"\breturn\s+[^;]+;", body), body
        assert re.search(r"\breturn\s+[^;]+;", source(number, route))
        dispatch = source(start + 0x80, route)
        assert "__alternative_applied" in dispatch and "return_cursor(" in dispatch, dispatch
        assert "dc cvac" not in dispatch and re.search(r"\breturn\s+[^;]+;", dispatch), dispatch
        crc = source(start + 0xA0, route)
        assert re.search(r"\buint32_t\s+crc32_le\(uint32_t\s+\w+,\s*uint8_t\s*\*\s*\w+,\s*uint64_t\s+\w+\)", crc), crc
        assert re.search(r"\buint32_t\s+crc32_le_base\(uint32_t(?:\s+\w+)?,\s*uint8_t\s*\*(?:\s*\w+)?,\s*uint64_t(?:\s+\w+)?\)", crc), crc
        assert "__alternative_applied" in crc, crc
        selection = source(switch, route)
        assert "__alternative_applied" in selection, selection
        assert re.search(r'"i"\(\s*(?:9|0x0*9)[uUlL]*\s*\)', selection, re.I), selection
        for value in ("(?:17|0x11)", "(?:29|0x1d)"):
            assert re.search(r"\b" + value + r"\b", selection, re.I), selection

    if elf:
        low = subprocess.run([neverd, "lift", str(path), "--dump-low"],
                             check=True, capture_output=True, text=True).stdout
        # A branch in the default bytes jumps when the selector is zero.
        # A relocated replacement branch jumps when the selector is nonzero.
        for site, comparison, target in ((owner + 4, "INT_EQUAL", start + 4),
                                          (switch + 4, "INT_NOTEQUAL", switch + 16)):
            occurrence = rf"\[{base + site:#x}\.\d+\]\s+"
            assert re.search(occurrence + comparison + r"\b[^\n]* cst:0x0:4\b", low, re.I), low
            assert re.search(occurrence + rf"COND_BR\s+cst:{base + target:#x}:8\b", low, re.I), low
        patched = folder / "patched"
        proc = subprocess.run([neverd, "patch", str(path), "--mode=inplace",
                               "-o", str(patched)], capture_output=True, text=True)
        assert proc.returncode and "relocating the arm64 Linux alternatives table" in (
            proc.stdout + proc.stderr), (proc.stdout, proc.stderr)
        assert not patched.exists()
        path = folder / "userspace.elf"
        path.write_bytes(linked_elf(make_image(start, magic=False), start, base))
        for route in ([], ["--llvm"]):
            same_name = source(start + 4, route)
            assert re.search(r"\breturn\s+[^;]+;", same_name), same_name
            # An explicit alternatives section identifies its own control flow
            # even when a same-named ELF function has no kernel declaration.
            section_choice = source(switch, route)
            assert "__alternative_applied" in section_choice, section_choice
        return
    for kwargs in ({"overlap": True}, {"bad_index": True}, {"magic": False}):
        path = folder / ("Image-" + next(iter(kwargs)))
        path.write_bytes(make_image(start, **kwargs))
        for route in ([], ["--llvm"]):
            ordinary = source(owner, route)
            assert "__alternative_applied" not in ordinary, ordinary
            assert "dc cvap" not in ordinary, ordinary
            if "overlap" not in kwargs:
                assert re.search(r"\breturn\s+[^;]+;", ordinary), ordinary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", required=True)
    args = parser.parse_args()
    for start, base in [(0x140, 0), (0x220, 0x510000)]:
        with tempfile.TemporaryDirectory() as directory:
            check(args.neverd, Path(directory), start, base)
        with tempfile.TemporaryDirectory() as directory:
            check(args.neverd, Path(directory), start, base + 0x10000, elf=True)


if __name__ == "__main__":
    main()
