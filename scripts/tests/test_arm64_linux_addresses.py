#!/usr/bin/env python3
"""Check linker-reserved arm64 Linux pages through the three source views."""

import argparse
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from test_arm64_linux_alternatives import make_image


def kernel(base, page, *, boot=True, symbol="reserved_pg_dir", packed=False,
           image_size=None, symbol_offset=0, symbol_size=0, target=None, boot_end=None,
           nvhe=None, word="runtime_offset", vectors=None, setup_slot=0):
    """A boot header, an unmapped linker reservation, and a writable word."""
    end = page + 0x2000
    payload = bytearray(0x4000)
    struct.pack_into("<Q", payload, 0x1010, end if image_size is None else image_size)
    if boot:
        struct.pack_into("<I", payload, 0x1038, 0x644D5241)

    def adrp(reg, offset):
        pages = offset >> 12
        return 0x90000000 | (pages & 3) << 29 | (pages >> 2) << 5 | reg

    # x0->field = (uintptr_t)page - *runtime_offset
    target = page if target is None else target
    words = (adrp(9, target), 0x91000129 | (target & 0xfff) << 10,
             adrp(8, page + 0x1000), 0xF9401108, 0xCB080128, 0xF9000408, 0xD65F03C0)
    if nvhe is not None:
        # Call __hyp_pa(fn) through a displacement in a segment that also
        # contains a relocated pointer. Exercise both ADRP + ADD and ADR.
        at = 0x200 + nvhe.get("interior", 0)
        function = (adrp(10, 0), 0x9100014A | at << 10)
        if nvhe.get("relaxed"):
            function = (0x1000000A | (at - 0x10C) << 3,)
        elif nvhe.get("scalar"):
            # MOVZ + ADD reproduces the address bits without PC provenance.
            assert base & 0xFFFF0000 == base
            function = (0xD2A0000A | (base >> 16) << 5, function[1])
        words = (0xA9BF7BFD, adrp(9, page + 0x1000), 0xF9401129, *function,
                 0x8B0A012A, 0xD63F0140, 0xA8C17BFD, 0xD65F03C0)
        struct.pack_into("<2I", payload, 0x1200, 0xD503245F, 0xD65F03C0)
    struct.pack_into(f"<{len(words)}I", payload, 0x1100, *words)
    # The boot stub forms a page address in a gap, then branches through
    # the physical register. No bytes are read from the reservation.
    struct.pack_into("<3I", payload, 0x1300, adrp(1, target), 0xAA0003E8, 0xD61F0100)
    struct.pack_into("<Q", payload, 0x2020, 0xBADFEED)
    data = 0x3000 if packed else 0x2000
    struct.pack_into("<Q", payload, data + 32, 0x12345678)

    strings = bytearray(b"\0")

    def name(text):
        index = len(strings)
        strings.extend(text.encode() + b"\0")
        return index

    symbols = bytearray(24)
    entries = [
        ("_text", 0x10, 1, 0, 0), ("probe", 0x12, 1, 0x100, len(words) * 4),
        (symbol, 0x10, 1, target + symbol_offset, symbol_size),
        ("cpu_resume", 0x12, 1, 0x300, 12),
    ]
    if nvhe is not None:
        entries += [
            (nvhe.get("name", "__kvm_nvhe_hyp_physvirt_offset"),
             nvhe.get("kind", 0x11), 2, page + 0x1020, nvhe.get("size", 8)),
            ("__kvm_nvhe_switch", 0x12, 1, 0x200, 8),
        ]
    else:
        entries.append((word, 0x11, 2, page + 0x1020, 8))
    if vectors is not None:
        # Slot zero bypasses the table. This exception vector has no STT_FUNC.
        entries += [("__kvm_nvhe_host_hcall", 0x11, 2, page + 0x1100, 16),
                    ("__kvm_nvhe_handle___kvm_flush_vm_context", 0x12, 1, 0x380, 4),
                    ("__kvm_nvhe___kvm_hyp_init", 0x10, 1, 0x800, 0x480),
                    ("setup", 0x12, 1, 0x340, 16)]
        struct.pack_into("<4I", payload, 0x1340, 0x52B8C000, 0xD2800541, 0xD4000002, 0xD65F03C0)
        # Populate the handler index. An empty table can hide an invalid
        # lookup of a reserved hash key for the setup slot.
        struct.pack_into("<2Q", payload, data + 0x100, setup_slot, base + 0x380)
        struct.pack_into("<I", payload, 0x1380, 0xD65F03C0)
        struct.pack_into("<I", payload, 0x1800, 0x14000002)
        struct.pack_into("<I", payload, 0x1C00, 0x14000002 if vectors else 0xD503201F)
    if boot_end is not None:
        entries.append(("_end", 0x10, 2, boot_end, 0))
    for label, kind, section, offset, size in entries:
        symbols.extend(struct.pack("<IBBHQQ", name(label), kind, 0, section,
                                   base + offset, size))
    symtab = len(payload)
    payload.extend(symbols)
    sections = [bytes(64)]

    def section(label, kind, flags, va, offset, size, link=0, info=0, width=0):
        sections.append(struct.pack("<IIQQQQIIQQ", name(label), kind, flags,
                                    va, offset, size, link, info, 8, width))

    section(".head.text", 1, 6, base, 0x1000, 0x1000)
    section(".data", 1, 3, base + page + 0x1000, data, 0x1000)
    strings_index = 5 if nvhe is not None else 4
    section(".symtab", 2, 0, 0, symtab, len(symbols), strings_index, 1, 24)
    if nvhe is not None:
        slot = base + page + (0x1020 if nvhe.get("relocated") else 0x1028)
        section(".rela.dyn", 4, 2, 0, len(payload), 24, 3, 0, 24)
        payload.extend(struct.pack("<QQQ", slot, 1027, base + 0x200))  # R_AARCH64_RELATIVE
    section(".strtab", 3, 0, 0, len(payload), len(strings) + len(".strtab") + 1)
    payload.extend(strings)
    payload.extend(bytes(-len(payload) % 8))
    shoff = len(payload)
    payload.extend(b"".join(sections))
    ident = b"\x7fELF\x02\x01\x01" + bytes(9)
    struct.pack_into("<16sHHIQQQIHHHHHH", payload, 0, ident, 3, 183, 1, base,
                     64, shoff, 0, 64, 56, 2, 64, len(sections), strings_index)
    for i, (offset, flags) in enumerate(((0, 5), (page + 0x1000, 6))):
        struct.pack_into("<IIQQQQQQ", payload, 64 + i * 56, 1, flags,
                         0x1000 * (i + 1), base + offset, base + offset,
                         0x1000, 0x1000, 0x1000)
    return payload


def flat_probe(page, symbol, *, target=None):
    data = make_image(0x140, indexed_kallsyms=True, extra_symbols=[
        (0x100, "Tprobe"), (page, "T" + symbol),
        (page + 0x1020, "D__start_ro_after_init"),
        (page + 0x1020, "Druntime_offset"), (page + 0x1028, "D__end_ro_after_init")])
    data.extend(bytes(page + 0x2000 - len(data)))
    struct.pack_into("<Q", data, 16, len(data))
    data[0x100:0x11c] = kernel(0, page, target=target)[0x1100:0x111c]
    return data


def efi_probe(base, symbols):
    """An EFI Image reading a zero word in .hyp.rodata from executable .text."""
    data = make_image(0x1200, indexed_kallsyms=True, extra_symbols=[
        (0x1000, "Tprobe"), (0x3000, "R__end_rodata"), (0x3000, "D__hyp_rodata_start"),
        (0x4000, "Didmap_pg_dir"), (0x4000, "D__hyp_rodata_end"), *symbols])
    data.extend(bytes(0x5000 - len(data)))
    data[:2] = b"MZ"
    struct.pack_into("<Q", data, 16, len(data))
    struct.pack_into("<I", data, 0x3C, 0x40)
    data[0x40:0x200] = bytes(0x1C0)
    struct.pack_into("<4sHHIIIHH", data, 0x40, b"PE\0\0", 0xAA64, 1, 0, 0, 0, 240, 0x202)
    opt = 0x58
    struct.pack_into("<H", data, opt, 0x20B)
    struct.pack_into("<IIQII", data, opt + 16, 0x1000, 0x1000, base, 0x1000, 0x200)
    struct.pack_into("<IIIH", data, opt + 56, len(data), 0x1000, 0, 10)
    struct.pack_into("<I", data, opt + 108, 16)
    struct.pack_into("<8sIIIIIIHHI", data, opt + 240, b".text", 0x4000, 0x1000, 0x4000,
                     0x1000, 0, 0, 0, 0, 0x60000020)
    # adrp x9, +0x2000; ldr x0, [x9, #32]; ret
    struct.pack_into("<3I", data, 0x1000, 0xD0000009, 0xF9401120, 0xD65F03C0)
    return data


def check(neverd, folder):
    output = folder / "probe.c"

    def decompile(route, *options, entry=0x100):
        return subprocess.run([neverd, "decompile", str(target), "--no-debug",
                               f"--func={base + entry:#x}", *options, *route,
                               "-o", str(output)],
                              capture_output=True, text=True)

    routes = (["--llvm"], ["--llvm", "--llvm-opt=O0"], [])
    for base, page, symbol, packed in ((0x530000, 0x2000, "reserved_pg_dir", False),
                                       (0xFFFFFF8100000000, 0x5000, "swapper_pg_dir", True)):
        target = folder / "vmlinux"
        target.write_bytes(kernel(base, page, symbol=symbol, packed=packed))
        for route in routes:
            result = decompile(route)
            assert not result.returncode, result.stderr
            source = output.read_text()
            assert "__builtin_trap" not in source and f"0x{base + page:X}" not in source, source
            assert " - " in source and " + 8" in source, source
            if route:
                assert "original loaded image storage" in source, source
                assert re.search(rf"\b(?:0x{page:X}|{page})(?:ULL)?\b", source), source
            else:
                assert symbol in source and "runtime_offset" in source, source
                assert "0x12345678" in source and "0xBADFEED" not in source, source
            result = decompile(route, entry=0x300)
            assert not result.returncode, result.stderr
            boot = output.read_text()
            assert "naked" in boot and "__builtin_trap" not in boot, boot
            assert f"adrp x1, __neverd_aarch64_page_{base + page:x}" in boot, boot
            assert "br x8" in boot, boot
        for valid, slot in ((True, 0), (False, 0), (True, 2**64 - 2)):
            target.write_bytes(kernel(base, page, vectors=valid, setup_slot=slot))
            for route in routes:
                result = decompile(route, entry=0x340)
                assert not result.returncode, result.stderr
                setup = output.read_text()
                assert "hvc #0x0" in setup and ' __asm__("x1")' in setup, setup
                assert (' __asm__("x7")' not in setup) == (valid and not slot), setup
        for options in ({"boot": False}, {"symbol": "unrelated_label"},
                        {"image_size": page}, {"symbol_size": 8}, {"symbol_offset": 1}):
            target.write_bytes(kernel(base, page, **options))
            for route in routes[:2]:
                result = decompile(route)
                assert result.returncode and "incomplete relocatable" in result.stderr, result

        # A core file, an empty section or a truncated header cannot
        # establish the boot format. Keep the original program headers.
        if packed:
            data = kernel(base, page, packed=True)
            first = struct.unpack_from("<Q", data, 40)[0] + 64
            for fmt, at, value in (("<H", 16, 4), ("<I", first + 4, 8),
                                   ("<Q", first + 32, 60)):
                changed = bytearray(data)
                struct.pack_into(fmt, changed, at, value)
                target.write_bytes(changed)
                segments = json.loads(subprocess.check_output(
                    [neverd, "segments", str(target), "--json"], text=True))
                assert [s["name"] for s in segments] == ["LOAD_0", "LOAD_1"], segments

        # The kernel can relocate this word even when its file value is nonzero.
        target.write_bytes(kernel(base, page, word="kallsyms_relative_base"))
        result = decompile([])
        assert not result.returncode, result.stderr
        source = output.read_text()
        assert re.search(r"extern u?int64_t kallsyms_relative_base;", source), source
        assert "0x12345678" not in source, source

        # The call must still add the live word, never the file initializer
        # or the neighbouring relocated function pointer.
        target.write_bytes(kernel(base, page, nvhe={"relaxed": packed}))
        for route in routes:
            result = decompile(route)
            assert not result.returncode, result.stderr
            source = output.read_text()
            assert "__builtin_trap" not in source, source
            call = next(line for line in source.splitlines()
                        if line.startswith("    ") and "__neverd_aarch64_raw_call(" in line)
            assert "__kvm_nvhe_switch" in call and " + " in call, call
            if route:
                assert f"unk_{base:X} + {page + 0x1020}" in source, source
            else:
                assert "kvm_nvhe_hyp_physvirt_offset" in call, call
        invalid = [{"relocated": True}, {"name": "other_word"}, {"size": 4},
                   {"kind": 0x10}, {"interior": 4}]
        if not packed:
            invalid.append({"scalar": True})
        for case in invalid:
            target.write_bytes(kernel(base, page, nvhe={"relaxed": packed, **case}))
            for route in routes[:2]:
                result = decompile(route)
                assert result.returncode and "no complete code-slot role" in result.stderr, result

        # The final page table lives beyond the last load segment. Only
        # matching boot and linker bounds can extend the original span.
        end = page + 0x5000
        for label, offset in (("init_pg_dir", end - 0x1000), ("_end", end)):
            def after_data(size):
                return kernel(base, page, symbol=label, target=offset, image_size=size,
                              boot_end=end if label != "_end" else None)

            target.write_bytes(after_data(end))
            for route in routes:
                result = decompile(route)
                assert not result.returncode, result.stderr
                source = output.read_text()
                if route:
                    assert f"0x{offset:X}ULL" in source and f"[{end}]" in source, source
                else:
                    assert f'__asm__("{label}")' in source, source
            target.write_bytes(after_data(end + 0x1000))
            for route in routes[:2]:
                result = decompile(route)
                assert result.returncode and "incomplete relocatable" in result.stderr, result

        # Physical address expressions also use the start of the Image
        # and the unaligned end of the initialization code.
        for label, offset in (("_text", 0), ("_einittext", 0xA70)):
            target.write_bytes(kernel(base, page, target=offset,
                                      symbol=label if offset else "start_alias"))
            for route in routes:
                result = decompile(route)
                assert not result.returncode, result.stderr
                source = output.read_text()
                if route:
                    assert f"unk_{base:X}" in source and " - " in source, source
                    if offset:
                        assert f"0x{offset:X}ULL" in source, source
                else:
                    assert f'__asm__("{label}")' in source, source
                    assert f"(uintptr_t)neverd_data_{label}" in source, source

        # The vector table's exact bound can be published as an address.
        vectors = "__bp_harden_el1_vectors"
        for extent in (2048, 0):
            target.write_bytes(kernel(base, page, target=0x1000, symbol=vectors,
                                      symbol_offset=-2048, symbol_size=extent))
            result = decompile([])
            assert not result.returncode, result.stderr
            source = output.read_text()
            assert (f"{vectors}[2048]" in source) == bool(extent), source

        # A flat kernel can give linker assignments the preceding text
        # section's type, and store the runtime word in read-only code.
        target = folder / "probe.Image"
        target.write_bytes(flat_probe(page, symbol))
        for route in routes:
            result = decompile(route, "--loader=binary", "--processor=aarch64",
                               f"--load-base={base:#x}")
            assert not result.returncode, result.stderr
            source = output.read_text()
            assert "__builtin_trap" not in source and " - " in source, source
            if route:
                assert "original loaded image storage" in source, source
                assert f"unk_{base:X} + {page + 0x1020}" in source, source
            else:
                assert symbol in source and f"{base + page + 0x1020:X}" in source, source

    # ADRP to the zero-based Image followed by ADD #0 has two zero
    # operands with different provenance. The address must survive.
    base = 0
    target = folder / "zero.Image"
    target.write_bytes(flat_probe(0x2000, "reserved_pg_dir", target=0))
    for route in routes:
        result = decompile(route, "--loader=binary", "--processor=aarch64")
        assert not result.returncode, result.stderr
        source = output.read_text()
        assert not re.search(r"\b0 - ", source) and "__builtin_trap" not in source, source
        assert ("unk_0" if route else "neverd_data__text") in source, source

    # Older kallsyms excludes all internal nVHE names. When a name is
    # available, the neighbouring constant remains eligible for folding.
    base = 0x530000
    target = folder / "probe.efi"
    offset = "D__kvm_nvhe_hyp_physvirt_offset"
    for symbols, live in (([], True),
                          ([(0x3020, offset), (0x3028, "Dnext_word")], True),
                          ([(0x3018, offset), (0x3020, "Dnext_word")], False),
                          ([(0x3020, "Dunrelated")], False)):
        target.write_bytes(efi_probe(base, symbols))
        for route in routes:
            result = decompile(route, entry=0x1000)
            assert not result.returncode, result.stderr
            source = output.read_text()
            assert "__builtin_trap" not in source, source
            if live:
                access = f"unk_{base:X} + {0x3020}" if route else f"unk_{base + 0x3020:X}"
                assert access in source and "return 0;" not in source, source
            else:
                assert "return 0;" in source, source


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--neverd", required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        check(args.neverd, Path(directory))
