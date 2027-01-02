#!/usr/bin/env python3
"""Recover arm64 kernel entry extents across local labels, fixups and patches."""

import argparse
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from test_arm64_linux_alternatives import (
    ADD, AUTIASP, BTI, CONTEXT_TABLE_OFFSET, DSB, ISB, NOP, PACIASP, POP_LR,
    POP_SCS, PUSH_LR, PUSH_SCS, REPLACEMENT_OFFSET, RET, TABLE_OFFSET,
    add_w0, branch, cbz_w1, guest_frame_words, kernel_frame_table,
    kernel_sources, linked_elf, make_image,
)
from test_arm64_linux_kvm import host_frame_words


def check_mutable_offsets(neverd, folder):
    # The first callee writes slot zero. A switch on the original slot
    # index is wrong even though all four initial offsets are known.
    entry, dispatch, writer, table = 0x240, 0x300, 0x600, 0x800
    data = make_image(0x1000, extra_symbols=[
        (dispatch, "Tdispatch"), (dispatch + 560, "Tafter"),
        (writer, "Tput"), (writer + 16, "Tend"), (table, "Dslots"), (table + 4, "Dnext")])
    struct.pack_into("<8I", data, entry, BTI, 0xA9BF7BF3, 0x2A0103F3,
                     branch(entry + 12, writer) | 1 << 31, 0x2A1303E0,
                     branch(entry + 20, dispatch) | 1 << 31, 0xA8C17BF3, RET)
    # CMP W0,#3; B.HI default; ADR X9,slots; ADR X10,first;
    # LDRB W11,[X9,W0,UXTW]; ADD X10,X10,X11,LSL #2; BR X10.
    struct.pack_into("<10I", data, dispatch, BTI, 0x71000C1F, 0x54001108,
                     0x10000009 | ((table - dispatch - 12) << 3), 0x1000008A,
                     0x3860492B, 0x8B0B094A, 0xD61F0140, 0x52800140, RET)
    struct.pack_into("<4I", data, dispatch + 544, 0x52800280, RET, 0x528003C0, RET)
    struct.pack_into("<4I", data, writer, BTI, 0x10000008 | ((table - writer - 4) << 3),
                     0x39000100, RET)
    data[table:table + 4] = bytes([0, 128, 0, 130])
    path, out = folder / "offsets.Image", folder / "offsets.c"
    path.write_bytes(data)
    opts = [str(path), "--loader=binary", "--processor=aarch64"]

    def check(body):
        # C promotes int8_t, whereas LLVMC can use unsigned literals.
        cases = [int(x, 0) & 255 for x in re.findall(
            r"\bcase (-?(?:0x[\da-fA-F]+|\d+))[uUlL]*:", body)]
        assert sorted(cases) == [0, 128, 130], body
        assert body.count("switch (") == 1 and "load_u8" in body, body
        assert body.count("__builtin_trap()") == 1, body
        assert body.index("default:") < body.index("__builtin_trap()"), body

    # --callees selects the default C route.
    subprocess.run([neverd, "decompile", *opts, f"--func={entry:#x}", "--callees",
                    "-o", str(out)], check=True)
    check(out.read_text())
    direct = dispatch - 8
    # A store just before a named BTI entry which has its own BL caller
    # must not swallow the dispatcher's switch.
    struct.pack_into("<2I", data, direct, 0x10000008 | ((table - direct) << 3),
                     0x39000101)
    path = folder / "store-before-dispatch.Image"
    path.write_bytes(data)
    for body in kernel_sources(neverd, [str(path), *opts[1:]], direct, out):
        assert re.search(r"\breturn [^;]*\bdispatch\(", body), body
        assert "switch (" not in body, body

    # Selecting just the callee does not freeze the named data object.
    # The omitted caller may already have changed the slot at entry.
    for body in kernel_sources(neverd, [str(path), *opts[1:]], dispatch, out):
        check(body)

    # To exercise the write and read in one body, put the BTI and symbol
    # before ADR X8,slots; STRB W1,[X8]. Keep the switch and slots in place.
    single = make_image(0x1000, extra_symbols=[
        (direct, "Tdispatch"), (dispatch + 560, "Tafter"),
        (table, "Dslots"), (table + 4, "Dnext")])
    struct.pack_into("<3I", single, direct, BTI,
                     0x10000008 | ((table - direct - 4) << 3), 0x39000101)
    single[dispatch + 4:dispatch + 560] = data[dispatch + 4:dispatch + 560]
    single[table:table + 4] = data[table:table + 4]
    path = folder / "store-then-read.Image"
    path.write_bytes(single)
    for body in kernel_sources(neverd, [str(path), *opts[1:]], direct, out):
        check(body)


def check_dummy_trampoline(neverd, folder):
    # This indirect jump pad takes LR and X9 as live-ins, not C arguments.
    start, base, entry = 0x1800, 0x610000, 0x400
    output = folder / "dummy-tramp.c"
    for case in ("plain", "bti-j", "elf", "wrong-restore", "wrong-return"):
        words = [0xD503249F] if case == "bti-j" else []
        words.extend([0xAA1E03EA, 0xAA0903FE, 0xD65F0140])
        if case == "wrong-restore":
            words[-2] = 0xAA0703FE  # MOV X30, X7, not the live-in X9
        if case == "wrong-return":
            words[-1] = RET
        size = len(words) * 4
        data = make_image(start, extra_symbols=[
            (entry, "Tdummy_tramp"), (entry + size + 4, "Tafter")])
        struct.pack_into(f"<{len(words) + 2}I", data, entry, *words, 0x89ABCDEF, RET)
        path = folder / ("tramp.elf" if case == "elf" else "tramp.Image")
        opts = [str(path)]
        if case == "elf":
            data = linked_elf(data, start, base, extra_symbols=[
                ("dummy_tramp", 0x12, 1, entry, size)])
        else:
            opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
        path.write_bytes(data)
        if not case.startswith("wrong"):
            rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
            assert any(int(r["addr"], 16) == base + entry and r["size"] == size for r in rows)
        for source in kernel_sources(neverd, opts, base + entry, output):
            if case.startswith("wrong"):
                assert "naked" not in source and "dummy_tramp" not in source, source
                continue
            assert "__attribute__((naked))" in source and "__builtin_trap" not in source, source
            assert "mov x10, x30" in source and "mov x30, x9" in source and "ret x10" in source


def check_assembly_extents(neverd, folder):
    # The next kallsyms name need not immediately follow head.S: a pool
    # of linked pointers or a run of unlisted EFI code can intervene.
    start, base, link = 0x800, 0x670000, 0xFFFF800012000000
    switch, pool, switched, callee = (start + n for n in (0x100, 0x120, 0x140, 0x180))
    copy = start + 0x40
    labels = [(switch, "T__primary_switch"), (switched, "T__primary_switched"),
              (callee, "Tstart_kernel"), (copy, "T__memcpy"), (copy + 32, "Tafter_copy")]
    for case in ("valid", "wrong-target", "interior", "patch", "patched-edge", "patched-away",
                 "missing-pad", "wrong-lr", "call", "patched-tail"):
        # Only the installed single-word branch can reach the padding.
        # It lives in DirectTarget, not the multi-word transfer list.
        replacement = start + REPLACEMENT_OFFSET + 72
        records = [(copy, replacement, 8, 4)] if case in ("patched-edge", "patched-away") else []
        data = make_image(start, contexts=True, extra_symbols=labels, extra_records=records)
        # ldr x8, =__primary_switched; adrp x0, ...; br x8
        struct.pack_into("<4I", data, switch, BTI, 0x580000E8, 0x90000000, 0xD61F0100)
        target = switched + 4 if case == "wrong-target" else switched
        struct.pack_into("<Q", data, pool, link + target)
        dest = callee + 4 if case == "wrong-target" else callee
        struct.pack_into("<6I", data, switched, BTI, 0xD280001D, 0xD280001E,
                         branch(switched + 12, dest), 0x180003E2, RET)
        if case == "missing-pad":
            struct.pack_into("<I", data, switched, NOP)
        elif case == "wrong-lr":
            struct.pack_into("<I", data, switched + 8, 0xD280003E)
        elif case == "call":
            struct.pack_into("<I", data, switched + 12, branch(switched + 12, dest) | 1 << 31)
        struct.pack_into("<2I", data, callee, BTI, branch(callee + 4, callee + 4))
        first = cbz_w1(copy, copy + 8) if case == "interior" else BTI
        if records:
            first = NOP
            to = copy + 12 if case == "patched-edge" else callee
            struct.pack_into("<I", data, replacement, branch(replacement, to))
        struct.pack_into("<8I", data, copy, first, RET, NOP, 0, 0, 0, 0, 0)
        if case in ("patch", "patched-tail"):
            record = start + CONTEXT_TABLE_OFFSET
            site = switched + 8 if case == "patched-tail" else copy + 8
            struct.pack_into("<i", data, record, site - record)
        path = folder / "extents.Image"
        path.write_bytes(data)
        opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        sizes = {int(row["addr"], 16) - base: row["size"] for row in rows}
        assert sizes[switch] == (64 if case == "wrong-target" else 16), (case, sizes)
        unproved = case in ("wrong-target", "missing-pad", "wrong-lr", "call", "patched-tail")
        assert sizes[switched] == (64 if unproved else 16), (case, sizes)
        full = case in ("interior", "patch", "patched-edge")
        assert sizes[copy] == (32 if full else 8), (case, sizes)
        assert pool not in sizes and switched + 16 not in sizes, sizes


def check_resume_extents(neverd, folder):
    # idmap.text: enter_vhe ends at ERET.  cpu_resume loads the virtual
    # resume entry from the aligned .ltorg after BR X8, not from code.
    start, base, link = 0x1800, 0x830000, 0xFFFF800012000000
    vhe, resume, target, enable = 0x504, 0x540, 0x680, 0x780
    pool = resume + 32
    labels = [(vhe, "tenter_vhe"), (resume, "Tcpu_resume"),
              (pool + 8, "Tafter_pool"), (target, "T_cpu_resume"),
              (enable, "T__enable_mmu")]
    path = folder / "resume.Image"
    for case in ("one-page", "two-pages", "nop", "target", "literal", "call",
                 "missing-msr", "branch", "patch", "not-padding"):
        records = [(resume - 4, start + 0x320, 5, 4),
                   (pool, start + 0x324, 6, 4)] if case == "patch" else []
        data = make_image(start, extra_symbols=labels, extra_records=records)
        struct.pack_into("<15I", data, vhe, 0xD508871F, 0xD503379F, 0xD5033FDF,
                         0xD53D1000, 0xD5181000, 0xD5033FDF, 0xD508751F, 0xD503379F,
                         0xD5033FDF, 0xD2A60A00, 0xF2810000, 0xD51D1000,
                         0xAA1F03E0, 0xD69F03E0, 0)
        pages = [0x90000001, 0x90000002] if case == "two-pages" else [0x90000001]
        call = resume + 12 + 4 * len(pages)
        words = [BTI, NOP, NOP, *pages,
                 branch(call, enable + 4 if case == "call" else enable) | 1 << 31,
                 0x58000008 | ((pool - call - 4) // 4) << 5, 0xD61F0100]
        struct.pack_into(f"<{len(words)}I", data, resume, *words)
        struct.pack_into("<Q", data, pool, link + target + (4 if case == "target" else 0))
        for addr in (pool + 8, target, enable):
            struct.pack_into("<2I", data, addr, BTI, RET)
        if case == "nop":
            struct.pack_into("<I", data, pool - 4, NOP)
        elif case == "missing-msr":
            struct.pack_into("<I", data, resume - 16, NOP)
        elif case == "literal":
            struct.pack_into("<I", data, call + 4, 0x58000048)
        elif case == "branch":
            struct.pack_into("<I", data, vhe + 20, cbz_w1(vhe + 20, resume - 4))
            struct.pack_into("<I", data, resume, cbz_w1(resume, pool))
        elif case == "not-padding":
            struct.pack_into("<I", data, resume - 4, RET)
            struct.pack_into("<I", data, pool - 4, RET)
        path.write_bytes(data)
        entries = json.loads(subprocess.check_output([
            neverd, "funcs", str(path), "--loader=binary", "--processor=aarch64",
            f"--load-base={base:#x}", "--json"]))
        sizes = {int(row["addr"], 16) - base: row["size"] for row in entries}
        live = case in ("branch", "patch", "not-padding")
        vhe_size = 60 if live or case == "missing-msr" else 56
        resume_size = 40 if live or case in ("target", "call", "literal") else 4 * len(words)
        assert sizes[vhe] == vhe_size and sizes[resume] == resume_size, (case, sizes)
        assert pool not in sizes and resume - 4 not in sizes, (case, sizes)
        if case != "one-page":
            continue

        # The physical body emitter must not append a fallthrough branch to
        # cpu_resume after ERET, but must keep the external literal reference.
        output = folder / "resume.c"
        for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
            def view(at):
                subprocess.run([neverd, "decompile", str(path), "--loader=binary",
                                "--processor=aarch64", f"--load-base={base:#x}", *route,
                                f"--func={base + at:#x}", "-o", str(output)], check=True)
                return output.read_text()

            text = view(vhe)
            assert "eret" in text and "udf" not in text and "b __neverd_" not in text, text
            text = view(resume)
            assert f"ldr x8, __neverd_aarch64_addr_{base + pool:x}" in text, text
            assert "br x8" in text and "__builtin_trap" not in text, text


def check_boot_stops(neverd, folder):
    start, base = 0x1800, 0x520000
    primary, target, slow, granule = 0x280, 0x2C0, 0x340, 0x380
    output = folder / "boot-blocks.c"
    for case in ("mismatch", "plain", "bti", "elf"):
        elf = case == "elf"
        path = folder / ("boot.elf" if elf else "boot.Image")
        prologue = [BTI] if case in ("bti", "elf") else []
        mismatch = case == "mismatch"
        parked = [*prologue, 0xD503205F, 0xD503207F,
                  branch(slow + 8 + 4 * len(prologue), slow + (4 if mismatch else 0))]
        stalled = [*prologue, 0xD2804042, 0x90000001, 0x91002021,
                   0xF9000020 if mismatch else 0xF9000022, 0xD5033FBF, 0xD5087621,
                   0xD503205F, 0xD503207F, branch(8, 0)]
        # preserve_boot_args consumes x0-x3 as machine state, not a C
        # argument list for the Image entry. New head.S also forms a
        # linker-reserved stack address beyond the loaded ELF segments.
        boot = [branch(primary, target) | 1 << 31, branch(primary + 4, target + 24) | 1 << 31]
        if elf:
            boot.extend([0x90000101, 0x9100003F])  # adrp x1, .+0x20000; mov sp, x1
        boot.append(branch(primary + len(boot) * 4, target + 28))
        size = len(boot) * 4
        symbols = [
            ("primary_entry", 0x10, 1, primary, size), ("helper", 0x12, 1, primary + size, 4),
            ("preserve_boot_args", 0x12, 1, target, 24),
            ("__secondary_too_slow", 0x02, 1, slow, len(parked) * 4),
            ("after_slow", 0x02, 1, slow + len(parked) * 4, 4),
            ("__no_granule_support", 0x02, 1, granule, len(stalled) * 4),
            ("after_stall", 0x02, 1, granule + len(stalled) * 4, 4)]
        data = make_image(start, contexts=True, extra_symbols=[
            (at, ("T" if info & 16 else "t") + name) for name, info, _, at, _ in symbols])
        if prologue:
            struct.pack_into("<II", data, 0, 0xFA405A4D, branch(4, primary))
        else:
            struct.pack_into("<I", data, 0, branch(0, target if mismatch else primary))
        save_args = [BTI, 0x90000008, 0x91380108, 0xA9000500, 0xA9010D02, RET, RET]
        for address, words in ((primary, boot), (target, save_args), (slow, parked),
                               (granule, stalled)):
            struct.pack_into(f"<{len(words) + 1}I", data, address, *words, RET)
        path.write_bytes(linked_elf(data, start, base, contexts=True,
                                    extra_symbols=symbols) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        entries = {int(f["addr"], 16) - base: f for f in json.loads(subprocess.check_output(
            [neverd, "funcs", *opts, "--json"]))}
        for name, _, _, at, size in (symbols[0], symbols[3], symbols[5]):
            if mismatch:
                assert at not in entries or entries[at]["size"] != size, name
                continue
            assert at in entries and entries[at]["size"] == size, name
            for text in kernel_sources(neverd, opts, base + at, output):
                assert re.search(rf"\bvoid {name}\((?:void)?\)", text), text
                assert "__attribute__((naked))" in text and "__builtin_trap" not in text, text
                if at == primary:
                    assert f"bl __neverd_aarch64_code_{base + target:x}" in text, text
                    assert f"b __neverd_aarch64_code_{base + target + 28:x}" in text, text
                    if elf:
                        assert f"adrp x1, __neverd_aarch64_page_{base + 0x20000:x}" in text, text
                else:
                    assert "wfe" in text and "wfi" in text and "b .-" in text, text
                    if at == granule:
                        assert "dc ivac, x1" in text and "dmb sy" in text, text


def check_boot_labels(neverd, folder):
    # head.S has two local EL paths within init_kernel_el. The boot status
    # includes the upper flags only when the EL2 path merges them into x0.
    start, base = 0x220, 0x530000
    boot = start + 0x304
    el1, el2 = boot + 12, boot + 24
    path, output = folder / "boot.Image", folder / "boot.c"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    eret = 0xD69F03E0
    for case in ("global", "misdirected", "legacy", "vhe", "flags", "mmu"):
        mmu = case == "mmu"
        flags = mmu or case == "flags"
        # mrs x0/x1, CurrentEL; cmp x0/x1, #8; b.eq init_el2.
        words = [0xD5384240 | mmu, 0xF100201F | (mmu << 5),
                 0x54000060 if case == "misdirected" else 0x54000080,
                 0xD518403E, 0x5281C220, eret]
        labels = [(boot, "Tinit_kernel_el"), (el1, "tinit_el1"),
                  (el2, "Tinit_el2" if case == "global" else "tinit_el2")]
        if case == "vhe":
            # ADR x0, stub; MSR ELR_EL1,x0; ERET. The stub returns by LR.
            words.extend((0x10000120, 0xD5184020, eret, 0xD2A60A00, 0xF2810000, 0xD5181000))
        if case == "flags":
            words.append(0xD2C00022)  # flag in bit 32
        words.append(0xD51C403E)
        if mmu:
            words.extend((0xB4000040, ISB, 0xD2C00022))  # cbz x0, 1f
        words.append(0x5281C240)
        if flags:
            words.append(0xAA020000)
        words.append(eret)
        if case == "vhe":
            labels.append((boot + len(words) * 4, "t__cpu_stick_to_vhe"))
            words.extend((0xD2800060, 0xD4000002, 0xD281C240, RET))
        end = boot + len(words) * 4
        labels.append((end, "Tafter_boot"))
        data = make_image(start, recovery=True, extra_symbols=labels)
        struct.pack_into(f"<{len(words) + 1}I", data, boot, *words, RET)
        path.write_bytes(data)
        listing = subprocess.check_output([neverd, "funcs", *opts, "--json"], text=True)
        entries = {int(row["addr"], 16) - base: row for row in json.loads(listing)}
        if case in ("global", "misdirected"):
            assert entries[boot]["size"] == el1 - boot, (case, entries[boot])
            assert entries[el2]["name"] == "init_el2", (case, entries[el2])
            continue
        assert entries[boot]["size"] == end - boot, (case, entries[boot])
        assert el1 not in entries and el2 not in entries, case
        result = "uint64_t" if flags else "uint32_t"
        args = r"uint64_t \w+" if mmu else r"(?:void)?"
        for text in kernel_sources(neverd, opts, base + boot, output):
            assert re.search(rf"\b{result} init_kernel_el\({args}\)", text), text
            assert text.count("eret") == (3 if case == "vhe" else 2), text
            assert "__neverd_aarch64_code_" not in text and "__neverd_aarch64_addr_" not in text, text
            assert ("orr x0, x0, x2" in text) == flags, text


def check_translation_exception(neverd, folder):
    # __kvm_at saves the exception registers and skips their restore on
    # success. A generic AT without the matching row has no such successor.
    start, base = 0x280, 0x680000
    fn, table = start + 0x40, start + 0x1B0
    pc = fn + 16
    labels = [(fn, "Ttranslate"), (fn + 48, "Tafter_translate"),
              (table, "T__start___kvm_ex_table"), (table + 8, "T__stop___kvm_ex_table")]
    for case in ("s1e1r", "poe", "other-fixup", "mismatched-save"):
        data = make_image(start, contexts=True, extra_symbols=labels)
        translate = 0xD5087940 if case == "poe" else 0xD5087800
        restore = 0xD51C4024 if case == "mismatched-save" else 0xD51C4023
        struct.pack_into("<12I", data, fn, BTI, 0x2A1F03E8, 0xD53C4002, 0xD53C4023,
                         translate, ISB, 0x14000004, 0xD51C4002, restore, 0x128001A8,
                         0x2A0803E0, RET)
        fixup = pc + (8 if case == "other-fixup" else 12)
        struct.pack_into("<ii", data, table, pc - table, fixup - (table + 4))
        path = folder / "at.Image"
        path.write_bytes(data)
        opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
        for text in kernel_sources(neverd, opts, base + fn, folder / "at.c"):
            if case in ("other-fixup", "mismatched-save"):
                assert "__kvm_ex_table" not in text, text
                continue
            assert text.count("__kvm_ex_table") == 1 and "__builtin_trap" not in text, text
            assert ".long 661b - ." in text and ".long 662b - ." in text, text
            assert ("at s1e1r" if case == "s1e1r" else "sys #0, c7, c9, #2") in text, text
            for register in ("spsr_el2", "elr_el2"):
                assert text.lower().count(register) == 2, text
            assert "naked" not in text and "if (" in text, text


def check_user_memory_faults(neverd, folder):
    # Inline get_user/put_user: the fault can write an error register
    # (legacy out-of-line code or a typed record) or jump to a label.
    start, base = 0x280, 0x720000
    fn, handler, table = (start + n for n in (0x40, 0x140, 0x1B0))
    pc, after = fn + 8, fn + 32
    for load in (True, False):
        for case in ("legacy", "typed", "goto", "wrong-register", "foreign"):
            typed = case != "legacy"
            size = 28 if case in ("goto", "foreign") else 20
            symbols = [(fn, "Tchecked_access"), (after, "Tafter_access"),
                       (table, "R__start___ex_table"),
                       (table + (12 if typed else 8), "R__stop___ex_table")]
            if not typed:
                symbols.extend([(handler, "T__entry_tramp_text_end"), (table, "T_etext")])
            data = make_image(start, contexts=True, extra_symbols=symbols)
            access = 0xB8400809 if load else 0xF8000801  # ldtr w9, [x0] / sttr x1, [x0]
            result = 0x8B080120 if load else 0xAA0803E0  # add x0, x9, x8 / mov x0, x8
            struct.pack_into("<7I", data, fn, BTI, 0x2A1F03E8, access, result, RET,
                             0x128001A0, RET)
            struct.pack_into("<2I", data, after, BTI, RET)
            if typed:
                target = fn + 20 if case == "goto" else after if case == "foreign" else pc + 4
                zero = 7 if case == "wrong-register" else 9 if load else 31
                fields = 0x3FF if target != pc + 4 else (zero << 5) | 8
                struct.pack_into("<iiHH", data, table, pc - table, target - (table + 4), 2, fields)
            else:
                fixup = [0x128001A8]  # mov w8, #-EFAULT
                if load:
                    fixup.append(0xD2800009)
                fixup.append(branch(handler + 4 * len(fixup), pc + 4))
                struct.pack_into(f"<{len(fixup)}I", data, handler, *fixup)
                struct.pack_into("<ii", data, table, pc - table, handler - (table + 4))
            elf = case in ("goto", "foreign")
            path = folder / ("access.vmlinux" if elf else "access.Image")
            opts = [str(path)]
            if elf:
                labels = [(n[1:], 0x12 if a in (fn, after) else 0x10, 1, a,
                           size if a == fn else 8 if a == after else 0) for a, n in symbols]
                data = linked_elf(data, start, base, contexts=True, extra_symbols=labels)
            else:
                opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
            path.write_bytes(data)
            for text in kernel_sources(neverd, opts, base + fn, folder / "access.c"):
                if case in ("wrong-register", "foreign"):
                    assert "__ex_table" not in text, text
                    continue
                assert text.count("__ex_table") == 1 and "__builtin_trap" not in text, text
                assert text.count("661: ldtr " if load else "661: sttr ") == 1, text
                assert (".hword 2, 1023" in text) == typed, text
                assert (".pushsection .fixup" in text) == (not typed), text
                assert ".long 661b - ." in text and ".long 662b - ." in text, text
                assert "after_access" not in text and "naked" not in text, text


def check_mte_page_tags(neverd, folder):
    """The page cursor is not an integer result; keep all memory-tag operations."""
    base, start = 0x520000, 0x1800
    add = 0x91004000  # add x0, x0, #16
    probes = [
        ("mte_clear_page_tags", 1, [0xD9A0001F, add], ("stgm",)),
        ("mte_zero_clear_page_tags", 1, [0xD9E02400], ("stz2g",)),
        ("mte_copy_page_tags", 2, [0xD9E00022, 0xD9A00002, add], ("ldgm", "stgm")),
        ("mte_save_page_tags", 2, [0xD9E00002, 0xF9000022, add], ("ldgm",)),
        ("mte_restore_page_tags", 2, [0xF9400022, 0xD9A00002, add], ("stgm",)),
        ("mte_clear_page_tags_count", 0, [0xD9A0001F, add], ("stgm",)),
    ]
    labels = [(0x400 + i * 0x20, "T" + name, 4 * (2 + len(words)))
              for i, (name, _, words, _) in enumerate(probes)]
    data = make_image(start, contexts=True, extra_symbols=[(a, s) for a, s, _ in labels],
                      symbol_prefixes=("Tmte_",))
    for (at, _, size), (_, _, words, _) in zip(labels, probes):
        struct.pack_into(f"<{size // 4}I", data, at, BTI, *words, RET)
    for elf in (False, True):
        path = folder / ("tag-page.elf" if elf else "tag-page.Image")
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=[
            (s[1:], 0x12, 1, at, n) for at, s, n in labels]) if elf else data)
        for (at, _, _), (name, argc, _, effects) in zip(labels, probes):
            for text in kernel_sources(neverd, opts, base + at, folder / "tag-page.c"):
                if argc:
                    signature = re.search(rf"\bvoid {name}\(([^)]*)\)", text)
                    assert signature and signature[1].count("*") == argc, text
                    assert not re.search(r"\breturn\s+[^;]", text), text
                else:
                    assert re.search(r"\breturn\s+[^;]", text), text
                for effect in effects:
                    assert f'"{effect} %0, [%1]"' in text, text
                assert "__builtin_trap" not in text and "naked" not in text, text


def check_linker_memory_patch(neverd, folder):
    # LLD gives the out-of-line access STT_FUNC, but both branches are B:
    # they carry the enclosing routine's registers in and back out.
    base, start, patch = 0xFFFF800013000000, 0x1800, 0x1280
    path = folder / "memory-patch.elf"
    for case in ("patch", "three", "global", "wrong-site", "wrong-base",
                 "wrong-rejoin", "call", "not-memory", "alias"):
        data = make_image(start)
        site = 0x1004 if case == "three" else 0x1000
        entry = site - 8
        name = f"__CortexA53843419_{base + site + (4 if case == 'wrong-site' else 0):X}"
        symbols = [("read_counter", 0x12, 1, entry, 24),
                   (name, 0x12 if case == "global" else 2, 1, patch, 8)]
        if case == "alias":
            symbols.append(("public_entry", 0x12, 1, patch, 8))
        # ADRP X9; LDR W0,[X0]; B patch; EOR W0,W0,W8; ADD W0,W0,#37; RET
        to_patch = branch(site, patch) | (0x80000000 if case == "call" else 0)
        struct.pack_into("<6I", data, entry, 0x90000009, 0xB9400000, to_patch,
                         0x4A080000, add_w0(37), RET)
        if case == "three":
            symbols[0] = ("read_counter", 0x12, 1, entry - 4, 28)
            struct.pack_into("<3I", data, entry - 4, 0x90000009, 0xB9400000, NOP)
        memory = 0xB9408928 if case != "wrong-base" else 0xB9408968
        struct.pack_into("<II", data, patch, NOP if case == "not-memory" else memory,
                         branch(patch + 4, site + (8 if case == "wrong-rejoin" else 4)))
        image = linked_elf(data, start, base, extra_symbols=symbols)
        struct.pack_into("<Q", image, 24, base)
        path.write_bytes(image)
        rows = json.loads(subprocess.check_output([neverd, "funcs", str(path), "--json"]))
        names = {r["name"] for r in rows if int(r["addr"], 16) == base + patch}
        if case == "alias":
            assert "public_entry" in names, (case, names)
        elif case in ("patch", "three"):
            assert not names, (case, names)
            for text in kernel_sources(neverd, [str(path)], base + symbols[0][3],
                                       folder / "memory-patch.c"):
                assert "0x25" in text or "37" in text, text
                assert "__Cortex" not in text and "__builtin_trap" not in text, text
        else:
            assert name in names, (case, names)


def check_kernel_sync_word(neverd, folder):
    # A boot routine can use a synchronization word in executable text.
    # A $d marker alone might be a KCFI type or a literal of a live frame.
    start, base, word = 0x1800, 0x730000, 0x520
    entry = word + 4
    output = folder / "wait.c"
    for case in ("elf", "no-data", "no-code", "no-label", "nested", "wrong-reg",
                 "overlap", "ordinary", "code-label", "raw", "alias", "fallthrough",
                 "incoming", "patched"):
        flat = case in ("raw", "alias", "fallthrough", "incoming", "patched")
        path = folder / ("word.Image" if flat else "word.elf")
        labels = [(word - 8, "Tprevious"), (word, "tready_count"),
                  (entry, "Twait_for_peers"), (entry + 32, "Tafter_wait")]
        if case == "alias":
            labels.append((word, "Tcode_entry"))
        data = make_image(start, magic=case != "ordinary", extra_symbols=labels)
        # ADR X4,word; LDAXR W17,[X4]; STR W17,[X4]; MOV W0,W17; RET
        code = [0x10FFFFE4, 0x885FFC91, 0xB9000091, 0x2A1103E0, RET]
        if case == "wrong-reg":
            code[1] ^= 1 << 5
        prior = cbz_w1(word - 8, word) if case == "incoming" else NOP
        struct.pack_into("<8I", data, word - 8, prior, NOP if case == "fallthrough" else RET,
                         13, *code)
        if case == "patched":
            field, repl = start + TABLE_OFFSET, start + REPLACEMENT_OFFSET
            struct.pack_into("<iiHBB", data, field, entry - field, repl - field - 4, 17, 4, 4)
        if flat:
            path.write_bytes(data)
            opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
        else:
            symbols = [("wait_for_peers", 0x12, 1, entry, len(code) * 4)]
            if case != "no-data":
                symbols.append(("$d.17", 0, 1, word, 0))
            if case != "no-code":
                symbols.append(("$x.18", 0, 1, entry, 0))
            if case != "no-label":
                symbols.append(("ready_count", 0x12 if case == "code-label" else 0, 1, word, 0))
            if case == "nested":
                symbols.append(("owner", 0x12, 1, word - 8, 12))
            if case == "overlap":
                symbols.append(("$x.19", 0, 1, word, 0))
            image = linked_elf(data, start, base, extra_symbols=symbols)
            struct.pack_into("<Q", image, 24, base)  # Linux boot header
            path.write_bytes(image)
            opts = [str(path)]
        sources = kernel_sources(neverd, opts, base + entry, output)
        high = next(sources)
        if case not in ("elf", "raw"):
            assert "&ready_count" not in high, (case, high)
            continue
        assert "ready_count = 0xD;" in high and "&ready_count" in high, (case, high)
        assert "ready_count = t" in high and "__builtin_arm_ldaex" in high, high
        for text in sources:
            assert "__builtin_arm_ldaex" in text and "__builtin_trap" not in text, text
            assert "original loaded image storage" in text, text
            assert f"+ 0x{word:X}ULL" in text and f"+ {word}" in text, text


def check_exception_boundaries(neverd, folder):
    # entry.S shares a tail with the compat handler. A caller can also
    # request that local label on its own. Only a fatal __bug_table record
    # allows a handler ending in BRK to drop the alignment before its peer.
    start, base = 0x1800, 0x620000
    bad, irq, ret, vectors, hyp, bugs = 0x500, 0x580, 0x700, 0x800, 0x900, 0xA00
    pairs = [(r << 15) | ((r + 1) << 10) | (31 << 5) | r for r in range(0, 30, 2)]
    save = [0xA9000000 | p for p in pairs]
    restore = [0xD5184035, 0xD5184016] + [0xA9400000 | p for p in pairs]
    barrier = [0xD503379F, ISB]
    helper, trap = 0xC00, bad + 68
    inner, tail = irq + 64, irq + 68
    regs = [*range(2, 18, 2), 29]
    frame = [0xA9BF03E0 | r | ((r + 1) << 10) for r in regs]
    frame.append(branch(hyp + 36, helper) | 1 << 31)
    frame.extend(0xA8C103E0 | r | ((r + 1) << 10) for r in reversed(regs))
    frame.extend([0xA8C107E0, 0xD69F03E0, *barrier])
    hyp_end = hyp + len(frame) * 4
    output = folder / "exceptions.c"
    for case in ("plain", "elf", "split", "warn", "alias", "incoming", "patch", "bad-pair"):
        elf = case in ("elf", "bad-pair")
        split = case == "split"
        path = folder / ("exceptions.elf" if elf else "exceptions.Image")
        prefix = [cbz_w1(ret, ret + 4 * (1 + len(restore) + 6))] if split else [0xF9400393]
        body = [*prefix, *restore, 0xF9407BFE, 0x910543FF, 0xD69F03E0, 0xD61F03C0, *barrier]
        finish, work = ret + 4, ret + 4 * len(body)
        if split:
            body.extend([0x910003E0, branch(work + 4, finish)])
        end = ret + 4 * len(body)
        if case == "incoming":
            body[0] = cbz_w1(ret, end + 4)
        names = [(bad, "el1_error_invalid", trap + 4 - bad), (irq, "el0_irq", tail + 4 - irq),
                 (inner, "el0_irq_naked", 0), (tail + 4, "after_irq", 4),
                 (ret, "ret_to_user", end - ret), (vectors, "vector_table", 4),
                 (hyp, "el2_error", 0), (hyp_end, "el2t_sync_invalid", 4),
                 (helper, "service", 4)]
        if split:
            names.extend([(finish, "finish_ret_to_user", 0), (work, "work_pending", 0)])
        extra = [(addr, "t" + n) for addr, n, _ in names]
        extra.extend([(bugs, "D__start___bug_table"), (bugs + 8, "D__stop___bug_table")])
        if case == "alias":
            extra.append((inner, "Tother_entry"))
        data = make_image(start, extra_symbols=extra)

        def put(at, words, limit=None):
            if limit is not None:
                words = words + [NOP] * ((limit - at) // 4 - len(words))
            struct.pack_into(f"<{len(words)}I", data, at, *words)

        put(helper, [RET])
        put(bad, [*save, 0x910003E0, branch(trap - 4, helper) | 1 << 31, 0xD4210000], irq)
        struct.pack_into("<iH", data, bugs, trap - bugs, int(case == "warn"))
        put(irq, [*save, NOP, 0x910003E0, branch(tail, ret), RET])
        put(ret, body, vectors)
        put(vectors, [RET])
        put(hyp, frame + [branch(hyp_end, hyp_end)])
        if case == "bad-pair":
            put(hyp + 40, [NOP])
        site = end if case == "patch" else work - 8
        replacement = start + REPLACEMENT_OFFSET + 80
        field = start + TABLE_OFFSET
        struct.pack_into("<iiHBB", data, field, site - field, replacement - field - 4, 17, 8, 8)
        put(replacement, [0xD50330FF, NOP])
        symbols = [(n, 0, 1, addr, z) for addr, n, z in names]
        symbols.extend([("__start___bug_table", 0x10, 1, bugs, 0),
                        ("__stop___bug_table", 0x10, 1, bugs + 8, 0)])
        path.write_bytes(linked_elf(data, start, base, extra_symbols=symbols) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
        found = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        sizes = {int(r["addr"], 16) - base: r["size"] for r in found}
        if case == "bad-pair":
            assert sizes.get(hyp) != hyp_end - hyp, sizes
            continue
        assert sizes[bad] == (irq - bad if case == "warn" else trap + 4 - bad), (case, sizes)
        assert sizes[irq] == (inner - irq if case == "alias" else tail + 4 - irq), (case, sizes)
        assert sizes[ret] == (vectors - ret if case in ("incoming", "patch") else end - ret), sizes
        if case not in ("plain", "elf", "split"):
            continue
        assert sizes[inner] == tail + 4 - inner and sizes[hyp] == hyp_end - hyp, sizes
        for addr, next_pc, token in [(bad, trap + 4, "brk"), (irq, inner, "mov x0, sp"),
                                     (inner, tail + 4, "mov x0, sp"),
                                     (ret, end, "br x30"), (hyp, hyp_end, "eret")]:
            for text in kernel_sources(neverd, opts, base + addr, output):
                assert "__attribute__((naked))" in text and "__builtin_trap" not in text, text
                assert token in text and f"b __neverd_aarch64_code_{base + next_pc:x}" not in text, text
                if addr == ret:
                    assert "eret" in text and "dsb nsh" in text and "d50330ff" in text, text
                    if split:
                        assert "mov x0, sp" in text, text
        if split:
            assert sizes[finish] == work - finish and sizes[work] == 8, sizes


def check_kpti_entries(neverd, folder):
    # Same banner for both ABIs: newer proc.S preserves the fourth argument
    # in X5 and can branch into the wait loop of a separate typed function.
    start, entry, base = 0x1800, 0x620, 0x530000
    name, waiter = "idmap_kpti_install_ng_mappings", "wait_linear_map_split_to_ptes"
    switch = [0x90000010, 0xAA1003F1, 0xD5182031, ISB, 0xD508871F, 0xD503379F, ISB]
    loop = [0x885F7C90, 0x11000610, 0x88117C90, 0x35FFFFB1, 0xD50320BF, 0xD503205F,
            0x885F7C90, 0x35FFFFD0, 0xD5182023, ISB, RET]
    shared_head = [BTI, 0xD5382023, 0x90000004, 0x91240084]
    for case in ("legacy", "inline", "shared", "elf", "target", "alias", "interior",
                 "cursor", "patched", "release", "restore"):
        old = case == "legacy"
        shared = case not in ("legacy", "inline")
        words = ([0xD5382023, 0x10FFFFC4] if old else
                 [BTI, 0xAA0303E5, *shared_head[1:]])
        gate = len(words)
        words.extend([0, 0xD50320BF, 0xD503205F, 0x885FFC91, 0x4A010231, 0x35FFFFB1])
        if old:
            words.extend([0xAA0203E5, 0xD50B7A25])  # mov x5,x2; dc cvac,x5
        else:
            words.extend([0xD5182022, ISB, NOP if case == "cursor" else 0xAA0503E0,
                          0xF900041F])  # msr ttbr1_el1,x2; mov x0,x5; str xzr,[x0,#8]
        walk = entry + (len(words) + 1) * 4
        words.extend([branch(walk - 4, walk), NOP if case == "release" else 0xB900009F, RET])
        secondary = entry + len(words) * 4
        words[gate] = 0x35000000 | ((len(words) - gate) << 5)
        words.extend(switch)
        labels = [(entry, "T" + name), (secondary, "t__idmap_kpti_secondary")]
        if old or case == "interior":
            labels.append((walk, "Tother" if case == "interior" else "tskip_pte"))
        if case == "alias":
            labels.append((secondary, "Tindependent"))
        symbols = []
        if shared:
            site = entry + len(words) * 4
            other = site + 8  # branch, then a type word (not part of either body)
            middle = other + 4 * (len(shared_head) + len(switch))
            words.append(branch(site, middle + 4 * (case == "target")))
            tail = [*shared_head, *switch, *loop]
            if case == "restore":
                tail[-3] = 0xD5182022
            labels.extend([(other, "T" + waiter), (middle, "tscondary_cpu_wait"),
                           (other + len(tail) * 4, "Tafter")])
            symbols.append((waiter, 0x12, 1, other, len(tail) * 4))
        else:
            words.extend(loop)
            labels.append((entry + len(words) * 4, "Tafter"))
        size = len(words) * 4
        data = make_image(start, contexts=True, extra_symbols=labels,
                          symbol_prefixes=("Tidmap_", "Twait_linear_map_", "t__idmap_"))
        struct.pack_into(f"<{len(words)}I", data, entry, *words)
        if shared:
            struct.pack_into(f"<{len(tail) + 1}I", data, other - 4, 0x19332A41, *tail)
        if case == "patched":
            record = start + CONTEXT_TABLE_OFFSET
            struct.pack_into("<i", data, record, middle - record)
        path = folder / ("kpti.elf" if case == "elf" else "kpti.Image")
        opts = [str(path)]
        if case == "elf":
            symbols.append((name, 0x12, 1, entry, size))
            data = linked_elf(data, start, base, contexts=True, extra_symbols=symbols)
        else:
            opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
        path.write_bytes(data)
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        declared = {int(r["addr"], 16) - base: r["size"] for r in rows}
        if case not in ("legacy", "inline", "shared", "elf"):
            assert declared.get(entry) != size, (case, declared.get(entry))
            continue
        assert declared.get(entry) == size and secondary not in declared, (case, declared)
        if shared:
            assert declared.get(other) == len(tail) * 4 and middle not in declared, declared
        for source in kernel_sources(neverd, opts, base + entry, folder / "kpti.c"):
            args = re.search(r"void " + name + r"\(([^)]*)\) \{", source)
            assert args and args[1].count(",") == (2 if old else 3), (case, source)
            assert not re.search(r"\breturn\s+\S|__builtin_trap", source), source
            assert "__wfe()" in source and "__builtin_arm_strex" in source, source
            assert source.lower().count('wsr64("ttbr1_el1"') >= 2, source


def check_secondary_holding_pen(neverd, folder):
    # Both the spin-table load and the WFE backedge are inside the helper.
    # Newer head.S keeps the result of init_kernel_el in X0 through the loop.
    start, base = 0x1800, 0x670000
    entry, release, flag, boot, startup = 0x680, 0x880, 0x400, start + 0x460, 0x800
    output = folder / "pen.c"
    name = "secondary_holding_pen"
    for case in ("legacy", "modern", "elf", "loop", "target", "flag", "mode",
                 "release", "patch", "alias"):
        elf, old = case == "elf", case not in ("modern", "elf")
        path = folder / ("pen.elf" if elf else "pen.Image")
        words = [] if old else [BTI, 0xAA1F03E0]
        words.append(branch(entry + len(words) * 4, boot + 4 * (case == "mode")) | 1 << 31)
        if old:
            words.append(branch(entry + len(words) * 4, flag + 4 * (case == "flag")) | 1 << 31)
        words.extend([0xD53800A0 if old else 0xD53800A2, 0xD2C01FE1, 0xF2A01FE1, 0xF29FFFE1,
                      0x8A010000 if old else 0x8A010042, 0x90000003,
                      0x91000063 | ((release + 8 * (case == "release")) << 10)])
        pen = entry + 4 * len(words)
        target = startup + 4 * (case == "target")
        words.extend([0xF9400064, 0xEB00009F if old else 0xEB02009F,
                      0x54000000 | ((target - pen - 8) // 4 << 5), 0xD503205F,
                      branch(pen + 16, pen + 4 * (case == "loop"))])
        size = 4 * len(words)
        labels = [(entry, "T" + name), (flag, "tset_cpu_boot_mode_flag"),
                  (pen, "tpen"), (entry + size, "Tsecondary_entry"),
                  (startup, "tsecondary_startup"), (release, "Dsecondary_holding_pen_release")]
        if case == "alias":
            labels.append((pen, "Tindependent"))
        data = make_image(start, contexts=True, extra_symbols=labels)
        struct.pack_into(f"<{len(words) + 1}I", data, entry, *words, RET)
        struct.pack_into("<I", data, flag, RET)
        struct.pack_into("<I", data, startup, RET)
        if case == "patch":
            field = start + CONTEXT_TABLE_OFFSET
            struct.pack_into("<i", data, field, pen + 12 - field)
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=[
            (name, 0x12, 1, entry, size), ("secondary_startup", 2, 1, startup, 4),
            ("set_cpu_boot_mode_flag", 2, 1, flag, 4),
            ("secondary_holding_pen_release", 0x11, 1, release, 8)
        ]) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
        funcs = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        declared = {int(r["addr"], 16) - base: r["size"] for r in funcs}
        if case not in ("legacy", "modern", "elf"):
            assert declared.get(entry) != size, (case, declared.get(entry))
            continue
        assert declared.get(entry) == size and pen not in declared, (case, declared.get(entry))
        for text in kernel_sources(neverd, opts, base + entry, output):
            assert re.search(r"void secondary_holding_pen\((?:void)?\)", text), text
            assert "__attribute__((naked))" in text and "__builtin_trap" not in text, text
            assert f"bl __neverd_aarch64_code_{base + boot:x}" in text, text
            assert (f"bl __neverd_aarch64_code_{base + flag:x}" in text) == old, text
            assert f"b.eq __neverd_aarch64_code_{base + startup:x}" in text, text
            assert ("mov x0, xzr" in text) != old, text
            assert ("cmp x4, x0" if old else "cmp x4, x2") in text, text
            assert "ldr x4, [x3]" in text and "wfe" in text and "b .-16" in text, text


def check_el1_exception_frame(neverd, folder):
    # kernel_ventry has already allocated pt_regs. X8 is interrupted state,
    # not the hidden result pointer, and the frame slots are not arguments.
    start, base, entry = 0x1800, 0x650000, 0x580
    pairs = [(r << 15) | ((r + 1) << 10) | (31 << 5) | r for r in range(0, 30, 2)]
    code = [0xA9000000 | pair for pair in pairs]
    code.extend([0x910543F5, 0xD5384036, 0xD5384017, 0xA90F57FE, 0x910003E0])
    call = len(code)
    code.extend([0, 0xD5184035, 0xD5184016])
    code.extend(0xA9400000 | pair for pair in pairs)
    code.extend([0xF9407BFE, 0x910543FF, NOP, 0xD69F03E0, 0xD503379F, ISB])
    size = 4 * len(code)
    end = entry + size
    following = (end + 63) & ~63
    code[call] = branch(entry + call * 4, following) | 1 << 31
    output = folder / "el1.c"
    for case in ("raw", "elf", "save", "patch", "branch", "live"):
        elf = case == "elf"
        path = folder / ("frame.elf" if elf else "frame.Image")
        data = make_image(start, contexts=True, extra_symbols=[
            (entry, "tel1_irq"), (following, "Tdispatch_irq")])
        body = code + [NOP] * ((following - end) // 4)
        if case == "save":
            body[4] ^= 1  # spills X9, not X8
        elif case == "branch":
            body[call] = cbz_w1(entry + call * 4, end + 4)
        elif case == "live":
            body[-1] = RET
        struct.pack_into(f"<{len(body) + 1}I", data, entry, *body, RET)
        site = end if case == "patch" else end - 8
        field = start + CONTEXT_TABLE_OFFSET
        replacement = start + REPLACEMENT_OFFSET + 80
        struct.pack_into("<iiHBB", data, field, site - field, replacement - field - 4, 17, 8, 8)
        struct.pack_into("<II", data, replacement, 0xD50330FF, NOP)  # sb; nop
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=[
            ("el1_irq", 0, 1, entry, size), ("dispatch_irq", 0x12, 1, following, 4)
        ]) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
        found = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        extent = next(r["size"] for r in found if int(r["addr"], 16) == base + entry)
        if case not in ("raw", "elf"):
            assert extent == following - entry, (case, extent)
            continue
        for text in kernel_sources(neverd, opts, base + entry, output):
            assert re.search(r"void el1_irq\((?:void)?\)", text), text
            assert "__attribute__((naked))" in text and "__builtin_trap" not in text, text
            assert "stp x8, x9" in text and "ldp x8, x9" in text and "eret" in text, text
            assert "dsb nsh" in text and "isb" in text and "d50330ff" in text, text
            assert f".Lneverd_aarch64_{base + entry:x}+{size - 8} - ." in text, text
            assert f"b __neverd_aarch64_code_{base + following:x}" not in text, text
        assert extent == size, (case, extent)


def check_typed_frame_boundaries(neverd, folder):
    # The weak implementation starts before its conditional PACIASP.
    # Its named neighbour can have no type or a unique, unseen type.
    start, base, left, pair, table = 0x1800, 0x650000, 0x480, 0x700, 0xA00
    path = folder / "typed-frames.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    valid = ("unknown-tail", "no-tail", "spin", "spin-bti", "storage", "storage-proof",
             "anchor", "local-key", "noreturn-bl", "ubsan", "b-to-nop", "nop-to-b")
    for case in valid + ("escape", "missing-aut", "bad-type", "incoming", "extra-gap",
                         "bad-anchor", "incoming-key", "escaping-key", "normal-bl", "unknown-brk",
                         "escaping-alt"):
        tag = 0xA540670C
        first = left + (16 if case in ("storage", "extra-gap") else 12)
        first_size = 12 if case in ("anchor", "bad-anchor") else 8
        guarded = first + first_size + 4
        tail = guarded + 24
        right = tail if case == "no-tail" else tail + 4
        witness = pair + (16 if case == "storage-proof" else 12)
        frames = kernel_frame_table(table, [(left, 8), (first, first_size), (guarded, 24),
                                             (right, 8), (pair, 8), (witness, 8)])
        labels = [(left, "Tprior"), (right, "Tnext"), (pair, "Tanchor"),
                  (witness, "Tproof"), (pair + 64, "Treport_cfi_failure"),
                  (table, "R__eh_frame_start"), (table + len(frames), "R__eh_frame_end")]
        callee, jumps = 0x600, 0x800
        if case.endswith("-bl"):
            labels.append((callee, "Tfortify_panic" if case == "noreturn-bl" else "Tordinary"))
        if case.endswith("-key"):
            labels += [(jumps, "D__start___jump_table"), (jumps + 16, "D__stop___jump_table")]
        data = make_image(start, extra_symbols=labels)
        data[table:table + len(frames)] = frames
        struct.pack_into("<II", data, left, cbz_w1(left, first) if case == "incoming" else BTI,
                         branch(left + 4, left))
        if case.endswith("-bl"):
            struct.pack_into("<I", data, left + 4, branch(left + 4, callee) | 1 << 31)
            struct.pack_into("<I", data, callee, 0xD4200020 if case == "noreturn-bl" else RET)
        elif case in ("ubsan", "unknown-brk"):
            struct.pack_into("<I", data, left + 4,
                             0xD42AA240 if case == "ubsan" else 0xD4200080)
        struct.pack_into("<III", data, first - 4, tag, add_w0(1), RET)
        if case == "spin":
            struct.pack_into("<II", data, first, 0xD503203F, branch(first + 4, first))
        elif case == "spin-bti":
            struct.pack_into("<II", data, first, BTI, branch(first + 4, first + 4))
        elif case in ("anchor", "bad-anchor"):
            # A type not seen elsewhere cannot prove an entry. The first
            # frame must establish its own authenticated entry and return.
            struct.pack_into("<4I", data, first - 4, tag + 1, PACIASP,
                             AUTIASP if case == "anchor" else NOP, RET)
        # Conditional skip to the final RET; both genuine entry and return
        # paths must still belong to this frame.
        dest = right if case == "escape" else guarded + 20
        struct.pack_into("<8I", data, guarded - 4, tag + (case == "bad-type"),
                         cbz_w1(guarded, dest), PACIASP, add_w0(2),
                         NOP if case == "missing-aut" else AUTIASP, RET, RET, tag + 2)
        struct.pack_into("<II", data, right, BTI, RET)
        struct.pack_into("<II", data, pair, BTI, RET)
        struct.pack_into("<III", data, witness - 4, tag, BTI, RET)
        if case.endswith("-key"):
            # Check both runtime arms. An incoming edge from the labelled
            # predecessor is just as significant as a cross-frame exit.
            site = left if case == "incoming-key" else guarded
            target = {"incoming-key": first, "escaping-key": right}.get(case, guarded + 20)
            struct.pack_into("<I", data, site, NOP)
            struct.pack_into("<iiq", data, jumps, site - jumps, target - jumps - 4,
                             0x900 - jumps - 8)
        if case in ("b-to-nop", "nop-to-b", "escaping-alt"):
            field, storage = start + TABLE_OFFSET, pair + 0x80
            struct.pack_into("<iiHBB", data, field, guarded - field,
                             storage - field - 4, 17, 4, 4)
            target = right if case == "escaping-alt" else guarded + 20
            for site in (guarded, storage):
                taken = (site == guarded) == (case == "b-to-nop")
                struct.pack_into("<I", data, site, branch(site, target) if taken else NOP)
        if case in ("storage", "storage-proof"):
            # A real ALT replacement can separate a symbol from a type
            # prefix; arbitrary bytes in that gap are not equivalent.
            field = start + TABLE_OFFSET
            storage = left + 8 if case == "storage" else pair + 8
            struct.pack_into("<I", data, storage, NOP)
            struct.pack_into("<iiHBB", data, field, pair + 0x80 - field,
                             storage - field - 4, 17, 4, 4)
            struct.pack_into("<I", data, pair + 0x80, add_w0(2))
        path.write_bytes(data)
        found = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        sizes = {int(r["addr"], 16) - base: r["size"] for r in found
                 if base + left < int(r["addr"], 16) < base + right}
        if case in valid:
            assert sizes == {first: first_size, guarded: 24}, (case, sizes)
        else:
            assert sizes.get(first) != first_size and sizes.get(guarded) != 24, (case, sizes)


def pair_dwarf(entry, size, *, scalar):
    """DWARF 4 C99: static struct bounds { u64 lo, hi; } range_leaf(void)."""
    # All abbreviation keys and form numbers fit in one ULEB128 byte.
    # Names use DW_FORM_string; DW_FORM_ref4 offsets start at the unit header.
    abbrev = bytes.fromhex(
        "01 11 01 13 05 11 01 12 06 0000 "        # compile_unit: language, PC range
        "02 24 00 03 08 3e 0b 0b 0b 0000 "        # base_type: name, encoding, size
        "03 13 01 03 08 0b 0b 0000 "              # structure_type: name, size
        "04 0d 00 03 08 49 13 38 0b 0000 "        # member: name, type, offset
        "05 2e 00 03 08 11 01 12 06 49 13 0000 00")  # subprogram: name, range, type
    unit = bytearray(struct.pack("<IHIBBHQI", 0, 4, 0, 8, 1, 0xC, entry, size))
    word = len(unit)
    unit.extend(b"\x02word\0\x07\x08")
    record = len(unit)
    unit.extend(b"\x03bounds\0\x10")
    for name, offset in ((b"lo", 0), (b"hi", 8)):
        unit.extend(b"\x04" + name + b"\0" + struct.pack("<IB", word, offset))
    unit.extend(b"\0\x05range_leaf\0")
    unit.extend(struct.pack("<QII", entry, size, word if scalar else record))
    unit.extend(b"\0")
    struct.pack_into("<I", unit, 0, len(unit) - 4)
    return [(".debug_abbrev", abbrev), (".debug_info", unit)]


def check_typed_register_pair(neverd, folder):
    # An orphaned weak definition and the one selected by the linker.
    # The next caller consumes both words from the selected definition.
    start, base, left, anchor, table = 0x1800, 0x5B0000, 0x480, 0x700, 0xA00
    path = folder / "pair.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    tag, other = 0x73169144, 0x6115AC90
    for case in ("pair", "landing", "scalar", "no-write", "mismatch", "consumed", "no-frames"):
        weak, strong = left + 12, anchor + 12
        landing = [BTI] if case == "landing" else []
        size = 12 + 4 * len(landing)
        caller = weak + size + 4
        ranges = [(left, 8), (weak, size), (caller, 20),
                  (anchor, 8), (strong, 12), (strong + 16, 8)]
        frames = kernel_frame_table(table, ranges)
        labels = [(left, "Tprior"), (caller, "Tconsumer"), (anchor, "Tstart"),
                  (strong, "Tselected"), (strong + 16, "Tother"),
                  (anchor + 64, "Treport_cfi_failure")]
        if case != "no-frames":
            labels += [(table, "R__eh_frame_start"), (table + len(frames), "R__eh_frame_end")]
        data = make_image(start, extra_symbols=labels)
        data[table:table + len(frames)] = frames
        # Two complete constant definitions. A scratch value consumed by
        # the other definition, however, is not by itself a return word.
        words = [0xAA1F03E0, 0x92800001] if case != "consumed" else [0x92800001, 0x91000420]
        struct.pack_into("<3I", data, left, BTI, RET, other if case == "mismatch" else tag)
        struct.pack_into(f"<{4 + len(landing)}I", data, weak, *landing, *words, RET, tag + 2)
        struct.pack_into("<5I", data, caller, PUSH_LR, branch(caller + 4, strong) | 1 << 31,
                         0x8B010000 if case != "scalar" else add_w0(2), POP_LR, RET)
        struct.pack_into("<9I", data, anchor, BTI, RET, tag, 0xD28000E0,
                         0xD2800121 if case != "no-write" else NOP, RET, other, BTI, RET)
        path.write_bytes(data)
        sources = kernel_sources(neverd, opts, base + weak, folder / "pair.c")
        high = next(sources)
        if case in ("pair", "landing"):
            assert "__int128" in high and "__builtin_trap" not in high, high
            for text in sources:
                assert "struct neverd_aggregate" in text or "__int128" in text, text
                assert "__builtin_trap" not in text, text
        else:
            assert "__int128" not in high and "struct neverd_aggregate" not in high, (case, high)

        if case != "pair":
            continue
        # Same instructions, with a complete DWARF record or a conflicting
        # scalar declaration. Neither may be silently turned into __int128.
        names = {addr: name[1:] for addr, name in labels}
        symbols = [(names[addr], 0x12, 1, addr, length)
                   for addr, length in ranges if addr != weak]
        for scalar in (False, True):
            elf = folder / ("scalar.elf" if scalar else "record.elf")
            debug = pair_dwarf(base + weak, size, scalar=scalar)
            elf.write_bytes(linked_elf(data, start, base, extra_symbols=symbols,
                                       frame_ranges=ranges, debug_sections=debug))
            for i, text in enumerate(kernel_sources(neverd, [str(elf)], base + weak,
                                                     folder / "debug.c")):
                assert "range_leaf(" in text and "__builtin_trap" not in text, text
                if scalar:
                    assert "uint64_t range_leaf(" in text and "return 0;" in text, text
                elif i == 0:
                    assert "bounds range_leaf(void)" in text, text
                    assert "return (bounds){0, -1};" in text, text
                else:
                    assert "return (struct " in text and "){0, -1};" in text, text


def check_padding_nop(neverd, folder):
    # An assembler can place an unlabelled NOP after alignment and only
    # then declare the callable body. Neither a call nor an alternative
    # landing on the NOP itself is such a padding-only guess.
    start, base, pad = 0x1800, 0x660000, 0x860
    entry, call = pad + 4, pad + 0x40
    path = folder / "aligned.elf"
    for case in ("bti", "bare", "call", "symbol", "patch", "replacement",
                 "unsized", "ordinary"):
        data = make_image(start, magic=case != "ordinary")
        syms = [("target", 0x12, 1, entry, 0 if case == "unsized" else 8)]
        first = add_w0(1) if case == "bare" else BTI
        struct.pack_into("<4I", data, pad - 4, 0, NOP, first, RET)
        callee = pad if case == "call" else entry
        struct.pack_into("<II", data, call, branch(call, callee) | (1 << 31), RET)
        if case == "symbol":
            syms.append(("labelled", 0x12, 1, pad, 4))
        if case == "patch":
            field, repl = start + TABLE_OFFSET, start + REPLACEMENT_OFFSET + 80
            struct.pack_into("<iiHBB", data, field, pad - field, repl - field - 4, 17, 4, 4)
            struct.pack_into("<I", data, repl, add_w0(1))
        if case == "replacement":
            field, site = start + TABLE_OFFSET, call + 0x10
            struct.pack_into("<iiHBB", data, field, site - field, pad - field - 4, 17, 4, 4)
            struct.pack_into("<I", data, site, add_w0(1))
        path.write_bytes(linked_elf(data, start, base, merge_table=case == "ordinary",
                                    extra_symbols=syms))
        found = json.loads(subprocess.check_output([neverd, "funcs", str(path), "--json"]))
        sizes = {int(r["addr"], 16) - base: r["size"] for r in found}
        assert entry in sizes, case
        # Replacement storage is never an independent function.
        keep = case not in ("bti", "bare", "replacement")
        assert (pad in sizes) == keep, (case, sizes.get(pad))


def check_shared_pan(neverd, folder):
    # A real BL targets the middle of the other helper. It must remain
    # separately selectable, without cutting the fallthrough into its body.
    start, base, owner = 0x1800, 0x670000, 0x840
    inner = owner + 20
    for case in ("flat", "elf", "missing-call", "wrong-ret", "wrong-offset"):
        elf = case == "elf"
        path = folder / ("pan.elf" if elf else "pan.Image")
        words = [0xD5382015, 0xF2503EBF, 0xB26A02F7, 0, 0x9269FAF7,
                 0xD5382035, 0x9240BEB5, 0xD14006B5, 0xD5182015]
        if not elf:
            words.append(ISB)
        words += [0x914006B5, 0xD5182035, ISB, RET]
        words[3] = 0x54000000 | ((len(words) - 4) << 5)  # b.eq final ret
        if case == "wrong-ret":
            words[3] -= 32
        if case == "wrong-offset":
            words[-4] += 0x400
        size = len(words) * 4
        syms = [("__swpan_entry_el1", 0, 1, owner, size),
                ("__swpan_entry_el0", 0, 1, inner, 0),
                ("__swpan_exit_el1", 0, 1, owner + size, 4)]
        data = make_image(start, extra_symbols=[(p, "t" + n) for n, _, _, p, _ in syms])
        struct.pack_into(f"<{len(words) + 1}I", data, owner, *words, RET)
        for i, dest in enumerate((owner, inner)):
            site, field = owner + 0x100 + 8 * i, start + TABLE_OFFSET + i * 12
            repl = start + REPLACEMENT_OFFSET + 12 * i
            if case == "missing-call":
                dest = owner
            struct.pack_into("<II", data, site, branch(site, dest) | (1 << 31), RET)
            struct.pack_into("<iiHBB", data, field, site - field, repl - field - 4, 17, 4, 4)
        path.write_bytes(linked_elf(data, start, base, extra_symbols=syms) if elf else data)
        opts = [str(path)] if elf else [str(path), "--loader=binary", "--processor=aarch64",
                                        f"--load-base={base:#x}"]
        found = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        sizes = {int(r["addr"], 16) - base: r["size"] for r in found}
        if case not in ("flat", "elf"):
            assert sizes[owner] == inner - owner, (case, sizes)
            continue
        assert (sizes[owner], sizes[inner]) == (size, size - 20), (case, sizes)
        for at in (owner, inner):
            graph = json.loads(subprocess.check_output(
                [neverd, "cfg", *opts, f"--func={base + at:#x}", "--json"]))
            pcs = {int(s.split(":")[0], 16) - base for n in graph["nodes"] for s in n["disasm"]}
            assert pcs == set(range(at, owner + size, 4)), (case, at, graph)
            for text in kernel_sources(neverd, opts, base + at, folder / "pan.c"):
                assert "naked" in text and "__builtin_trap" not in text, text
                assert "ttbr1_el1" in text.lower() and "ret" in text, text
                assert f"b __neverd_aarch64_code_{base + inner:x}" not in text, text


def check_kvm_shared_exits(neverd, folder):
    # The duplicated 32- and 64-bit slots select a single exception handler.
    # The synchronous workaround has two internal labels, not two more calls.
    start, table, base = 0x3200, 0x1800, 0x680000
    sync, leave = 0x1000, 0x800
    irq, err, host, abort, invalid = [sync + i for i in (100, 132, 164, 288, 380)]
    for case in ("flat", "elf", "nvhe", "bad-slot", "bad-exit", "bad-save", "bad-label"):
        elf = case == "elf"
        prefix = "__kvm_nvhe_" if case == "nvhe" else ""
        path = folder / ("shared.elf" if elf else "shared.Image")
        labels = [("el1_sync", sync), ("wa_epilogue", sync + 48), ("el1_trap", sync + 68),
                  ("el1_irq", irq), ("el1_error", err), ("el2_sync", host),
                  ("el2_error", abort), ("el2t_sync_invalid", invalid)]
        if case == "bad-label":
            labels.append(("alias_at_epilogue", sync + 48))
        syms = [(prefix + n, 0, 1, pc, 0) for n, pc in labels]
        syms += [(prefix + "__kvm_hyp_vector", 0x10, 1, table, 15 * 128 + 16),
                 ("leave_guest", 0x12, 1, leave, 12)]
        data = make_image(start, extra_symbols=[
            (p, ("T" if t else "t") + n) for n, t, _, p, _ in syms])
        def put(pc, ops):
            struct.pack_into(f"<{len(ops)}I", data, pc, *ops)
        put(leave, [BTI, add_w0(2), RET])
        put(sync, [0xD53C5200, 0xD35A7C00, 0xF100581F, 0xFA521804, 0x540001A1,
                   0xF94003E1, 0x52018021, 0x340000A1, 0x52003C21, 0x34000061,
                   0x52120021, 0x350000C1, 0xAA1F03E0, 0x910043FF,
                   0xD69F03E0, 0xD503379F, ISB])
        for pc, reason in ((irq - 32, 2), (irq, 0), (err, 1), (abort - 32, 3)):
            target = leave + 4 if case == "bad-exit" and reason == 1 else leave
            put(pc, [0x90000001, 0x91000020, 0xD53CD041, 0x8B010000, 0x91000000,
                     0xF9400001, 0xD2800000 | reason << 5, branch(pc + 28, target)])
        put(host, [0xD53C4000, 0x37A002C0])
        pairs = [((r + 1) << 10) | r for r in (*range(2, 18, 2), 29)]
        for pc in (host + 8, abort):
            put(pc, [0xA9BF03E0 | p for p in pairs] +
                [branch(pc + 36, leave) | (1 << 31)] +
                [0xA8C103E0 | p for p in reversed(pairs)] + [0xA8C107E0, 0xD69F03E0])
        put(invalid - 8, [0xD503379F, ISB, branch(invalid, leave)])
        if case == "bad-save":
            put(host + 40, [NOP])
        slots = [invalid] * 4 + [host, invalid, invalid, abort] + [sync, irq, irq, err] * 2
        if case == "bad-slot":
            slots[12] = irq
        for i, target in enumerate(slots):
            pc = table + i * 128
            put(pc, [0xD503221F, 0xA9BF07E0, 0xD503249F, branch(pc + 12, target)] + [NOP] * 28)
        path.write_bytes(linked_elf(data, start, base, extra_symbols=syms) if elf else data)
        opts = [str(path)] if elf else [str(path), "--loader=binary", "--processor=aarch64",
                                        f"--load-base={base:#x}"]
        found = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        sizes = {int(r["addr"], 16) - base: r["size"] for r in found}
        if case.startswith("bad-"):
            assert sizes[sync] == 48 and sizes[sync + 68] == 32, (case, sizes)
            continue
        for at, end in zip((sync, irq, err, host, abort), (irq, err, host, abort, invalid)):
            assert sizes.get(at) == end - at, (case, at, sizes)
            assert not any(at < p < end for p in sizes), (case, at, sizes)
        graph = json.loads(subprocess.check_output(
            [neverd, "cfg", *opts, f"--func={base + sync:#x}", "--json"]))
        pcs = {int(s.split(":")[0], 16) - base for n in graph["nodes"] for s in n["disasm"]}
        assert pcs == set(range(sync, irq, 4)) - {sync + 60, sync + 64}, (case, graph)
        for text in kernel_sources(neverd, opts, base + sync, folder / "shared.c"):
            assert "naked" in text and "eret" in text and "dsb nsh" in text, text
            assert "tpidr_el2" in text.lower() and "__builtin_trap" not in text, text
            assert f"b __neverd_aarch64_code_{base + leave:x}" in text, text


def check_sdei_resume(neverd, folder):
    # The firmware resumes at the RET addressed by X1, not by falling
    # through either of the parks after SMC and HVC.
    start, base, entry, caller = 0x1800, 0x630000, 0x500, 0x580
    output = folder / "sdei.c"
    name = "__sdei_handler_abort"
    park = branch(0, 0)
    exit_words = [0xF100045F, 0x54000061, 0xD4000003, park, 0xD4000002, park]
    for case in ("raw", "elf", "wrong-fid", "not-ret", "wrong-lr", "patched"):
        words = [0xD2C00000, 0xF2B88000, 0xF28004C0, 0x10000121,
                 0x90000002, 0xF9410042, *exit_words, RET]
        if case == "wrong-fid":
            words[2] = 0xF28004A0  # EVENT_COMPLETE cannot resume at X1.
        if case == "not-ret":
            words[3] -= 1 << 5  # ADR X1 points at B ., not the adjacent RET.
        if case == "wrong-lr":
            words[-1] = 0xD65F0020
        size = 4 * len(words)
        labels = [(entry, "T" + name), (entry + size, "Tafter_firmware"),
                  (caller, "Tsdei_handler_abort"), (caller + 24, "Tafter_abort")]
        data = make_image(start, contexts=True, extra_symbols=labels,
                          symbol_prefixes=("T__sdei_",))
        struct.pack_into(f"<{len(words)}I", data, entry, *words)
        struct.pack_into("<6I", data, caller, BTI, PUSH_LR,
                         branch(caller + 8, entry) | 1 << 31, DSB, POP_LR, RET)
        if case == "patched":
            table = start + CONTEXT_TABLE_OFFSET
            struct.pack_into("<i", data, table, entry + 12 - table)
        path = folder / ("sdei.elf" if case == "elf" else "sdei.Image")
        opts = [str(path)]
        if case == "elf":
            data = linked_elf(data, start, base, contexts=True, extra_symbols=[
                (name, 0x10, 1, entry, size), ("sdei_handler_abort", 0x12, 1, caller, 24)])
        else:
            opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
        path.write_bytes(data)
        valid = case in ("raw", "elf")
        if valid:
            cfg = json.loads(subprocess.check_output(
                [neverd, "cfg", *opts, f"--func={base + entry:#x}", "--json"]))
            resume = [node["id"] for node in cfg["nodes"]
                      if int(node["start"], 16) == base + entry + size - 4]
            assert len(resume) == 1 and not any(edge["to"] in resume for edge in cfg["edges"]), cfg
        elif case != "patched":
            cfg = json.loads(subprocess.check_output(
                [neverd, "cfg", *opts, f"--func={base + caller:#x}", "--json"]))
            assert max(int(node["end"], 16) for node in cfg["nodes"]) == base + caller + 12, cfg
        for source in kernel_sources(neverd, opts, base + entry, output):
            if not valid:
                assert "naked" not in source, (case, source)
                continue
            assert "__attribute__((naked))" in source and "_Noreturn" not in source, source
            assert "adr x1, .+36" in source, source
            assert "smc #0" in source and "hvc #0" in source and "ret" in source, source
            assert source.count("b .+0") == 2, source
        for source in kernel_sources(neverd, opts, base + caller, output):
            if valid:
                assert re.search(r"void sdei_handler_abort\((?:void)?\)", source), source
                assert "__sdei_handler_abort();" in source and "__builtin_trap" not in source, source
                assert "__dsb(" in source and "_Noreturn" not in source, source
            elif case != "patched":
                assert "__dsb(" not in source, (case, source)


def check_firmware_frames(neverd, folder):
    # SDEI can enter from a remapping trampoline. Save X30 and the old
    # SP together, call on the event stack, then either ask firmware to
    # exit or jump through X5 when the six-word exit is patched out.
    start, base = 0x1800, 0x720000
    entry, remap, unmap, resume = 0x400, 0x600, 0x700, 0x800
    exit_words = [0xF100045F, 0x54000061, 0xD4000003, branch(0, 0),
                  0xD4000002, branch(0, 0)]
    save = [0xA9100C22] + [0xA9000020 | reg << 15 | (reg + 1) << 10 | reg
                           for reg in range(4, 30, 2)]
    handler = [*save, 0x910003E4, 0xA90F103E, 0x910000BF,
               branch(entry + 68, start) | 1 << 31, 0xA94F049E, 0x9100003F,
               *exit_words, 0x92C00005, 0xF2BFEBE5, 0xF2940C85, 0xD61F00A0]
    frames = {
        entry: ("__sdei_asm_handler", handler),
        remap: ("__sdei_asm_entry_trampoline",
                [0xD5382024, 0xB6800104, 0xD5382024, 0x91400884, 0x924FF884,
                 0xD5182024, NOP, ISB, 0xAA1F03E4, 0xF9009024, 0x58000204, 0xD61F0080]),
        unmap: ("__sdei_asm_exit_trampoline",
                [0xF9409084, 0xB50000A4, 0xD5382024, 0xD1400884, 0xB2500084,
                 0xD5182024, *exit_words]),
        resume: ("swsusp_arch_suspend_exit",
                 [0xAA0503E6, 0xD5182026, ISB, 0xD508871F, 0xD503379F,
                  0xAA0003E6, 0xD5182026, ISB, 0xAA0103F5, 0xAA0203FE,
                  0xAA0403F8, 0xD50B7B24, DSB, 0xAA1503E6, 0xD5182026,
                  ISB, 0xD508711F, DSB, ISB, 0xB4000058, 0xD4000002, RET]),
    }
    labels = []
    for at, (name, words) in frames.items():
        labels.extend([(at, "T" + name), (at + len(words) * 4, "Tafter_" + name)])
    repl = 0x900
    data = make_image(start, extra_symbols=labels,
                      symbol_prefixes=("T__sdei_", "Tswsusp_"),
                      extra_records=[(entry + 80, repl, 65, 24),
                                     (resume + 44, repl + 24, 64, 4)])
    for at, (_, words) in frames.items():
        struct.pack_into(f"<{len(words)}I", data, at, *words)
    struct.pack_into("<7I", data, repl, *([NOP] * 6), 0xD50B7E24)
    struct.pack_into("<Q", data, remap + 104, base + entry)
    path = folder / "delegated.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    path.write_bytes(data)
    for at in frames:
        sources = kernel_sources(neverd, opts, base + at, folder / "delegated.c")
        for route, source in enumerate(sources):
            assert "naked" in source and "__builtin_trap" not in source, source
            if at == entry:
                assert "stp x30, x4" in source and "ldp x30, x1" in source, source
                assert "mov sp, x5" in source and "mov sp, x1" in source, source
                assert ".altinstructions" in source and "br x5" in source, source
            elif at == remap:
                assert f"ldr x4, __neverd_aarch64_addr_{base + remap + 104:x}" in source, source
                assert "br x4" in source, source
            elif at == unmap:
                if route == 0:  # HighC marks the non-returning declaration.
                    assert "_Noreturn" in source, source
                assert source.count("b .+0") == 2, source
                assert not re.search(r"\bret(?:aa|ab|urn)?\b", source), source
            else:
                assert "mov x30, x2" in source and "dc cvau" in source and "dc civac" in source, source
                assert ".altinstructions" in source and "hvc #0" in source, source
    for pc in (entry + 76, remap + 44, unmap + 44, resume + 36):
        struct.pack_into("<I", data, pc, NOP)
    path.write_bytes(data)
    rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
    for row in rows:
        addr = int(row["addr"], 16) - base
        assert addr not in frames or row["size"] != 4 * len(frames[addr][1]), row


def switch_pgd_words(entry, case):
    direct = case in ("direct", "elf")
    words = [] if case == "plain" else [BTI]
    isb, dsb = 0xD5033FDF, 0xD503379F
    if direct:
        words.extend([isb, 0xD53C1003, 0x927FF864, 0xD51C1004, isb, 0xD50C871F,
                      0xAA0003E5])
    else:
        words.extend([isb, 0xD53C1002, 0x927FF843, 0xD51C1003, isb, 0xD50C871F,
                      0xF9401403, 0xAA0303E4])
    site = entry + len(words) * 4
    if direct:
        words.extend([NOP, 0xD51C2005, 0x9100003F])
        if case == "elf":
            words.extend([dsb, isb])
    else:
        words.extend([NOP, 0xD51C2004, 0xF9400C00, NOP if case == "no-sp" else 0x9100001F])
    words.extend([0xD51C1003 if direct else 0xD51C1002, isb, 0xD508751F, dsb, isb,
                  0xD65F0040 if direct or case == "wrong-ret" else 0xD65F0020])
    return words, site


def check_pstate_alternatives(neverd, folder):
    # Normal LDXR completion and the typed -EFAULT edge both reach the
    # patch site. The stored MSR is neither a new entry nor unconditional.
    start, entry, base, table = 0x1800, 0x440, 0x620000, 0x800
    site, repl, alt = entry + 16, entry + 32, start + CONTEXT_TABLE_OFFSET
    labels = [("read_word", 0x12, 1, entry, 32), ("next", 0x12, 1, repl + 8, 8),
              ("__start___ex_table", 0x10, 1, table, 0),
              ("__stop___ex_table", 0x10, 1, table + 12, 0)]
    path = folder / "pstate.elf"
    for word, old, size, effect in (
            (0xD503409F, NOP, 4, "msr tco, #0x0"),
            (0xD500419F, NOP, 4, "msr pan, #0x1"),
            (0xD500407F, NOP, 4, "msr uao, #0x0"),
            (0xD503415F, NOP, 4, "msr dit, #0x1"),
            (0xD503429F, NOP, 4, None),  # not #0 or #1
            (0xD503409F, ISB, 4, None),
            (0xD503409F, NOP, 8, None)):
        data = make_image(start, contexts=True)
        # MOV W8,WZR; LDXR W9,[X0]; MOV W8,W9; patch; MOV W0,W8.
        struct.pack_into("<12I", data, entry, BTI, 0x2A1F03E8, 0x885F7C09, 0x2A0903E8,
                         old, NOP, 0x2A0803E0, RET, word, NOP, BTI, RET)
        struct.pack_into("<iiHH", data, table, entry + 8 - table, site - (table + 4), 2, 0x3E8)
        struct.pack_into("<iiHBB", data, alt, site - alt, repl - (alt + 4), 45, size, size)
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=labels))
        for src in kernel_sources(neverd, [str(path)], base + entry, folder / "pstate.c"):
            assert src.count("__ex_table") == 1 and "661: ldxr" in src, src
            assert "__builtin_trap" not in src, src
            assert re.search(r"0x(?:F{8})?FFFFFFF2|4294967282|-14\b", src, re.I), src
            assert src.count(".altinstructions") == int(effect is not None), src
            if effect:
                selected = src.index("__alternative_applied")
                assert src.index("661: ldxr") < selected < src.index(effect), src
            else:
                assert "msr " not in src, src


def check_release_alternatives(neverd, folder):
    # nVHE ticket and writer unlock both have a branch-free default.
    # The replacement performs an atomic RMW, not a second plain store.
    start, entry, base = 0x1800, 0x400, 0x620000
    for case in ("ticket", "writer", "wrong-base", "wrong-temp", "wrong-order"):
        writer = case in ("writer", "wrong-order")
        valid = case in ("ticket", "writer")
        if writer:
            # STLR WZR,[X0] -> SWPL WZR,WZR,[X0]
            old = [0x889FFC1F]
            new = [0xB83F801F if case == "wrong-order" else 0xB87F801F]
        else:
            # LDRH W12,[X0]; ADD W12,W12,#1; STLRH W12,[X0]
            # MOV W12,#1; STADDLH W12,[X0]; NOP
            old = [0x7940000C, 0x1100058C, 0x489FFC0C]
            new = [0x5280002C, 0x786C001F, NOP]
            if case == "wrong-base":
                new[1] |= 1 << 5
            if case == "wrong-temp":
                new[1] ^= 1 << 16
        code = [BTI, *old, 0x528000E0, RET]
        size = 4 * len(code)
        table = start + CONTEXT_TABLE_OFFSET
        # A literal sequence immediately following RET must not be promoted
        # into the public function list or consumed by normal fallthrough.
        repl = entry + size
        data = make_image(start, contexts=True,
                          extra_symbols=[(entry, "Tunlock"), (repl + 4 * len(new), "Tnext")])
        struct.pack_into(f"<{len(code) + len(new) + 2}I", data, entry, *code, *new, BTI, RET)
        struct.pack_into("<iiHBB", data, table, entry + 4 - table, repl - (table + 4),
                         27, 4 * len(new), 4 * len(new))
        for elf in (False, True):
            path = folder / ("release.elf" if elf else "release.Image")
            opts = [str(path)]
            if elf:
                path.write_bytes(linked_elf(data, start, base, contexts=True,
                                            extra_symbols=[("unlock", 0x12, 1, entry, size)]))
            else:
                path.write_bytes(data)
                opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
            rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
            assert not any(repl <= int(r["addr"], 16) - base < repl + len(new) * 4
                           for r in rows), rows
            for src in kernel_sources(neverd, opts, base + entry, folder / "release.c"):
                assert ("__alternative_applied" in src) == valid, (case, src)
                assert "__builtin_trap" not in src and "return 7;" in src, src
                if valid:
                    op = "__atomic_exchange_n" if writer else "__atomic_fetch_add"
                    assert op in src and "__ATOMIC_RELEASE" in src, src


def check_nvhe_switch_pgd(neverd, folder):
    # hyp-init.S changes SP before transferring to an explicit continuation.
    # The address literals after RET are neither instructions nor arguments.
    start, base, entry = 0x1800, 0x610000, 0x540
    name = "__kvm_nvhe___pkvm_init_switch_pgd"
    output = folder / "switch.c"
    for case in ("plain", "anonymous", "direct", "elf", "wrong-ret", "no-sp",
                 "unpatched", "inner", "wrong-cnp"):
        anonymous = case in ("anonymous", "unpatched", "inner")
        direct = case in ("direct", "elf")
        words, site = switch_pgd_words(entry, case)
        size = len(words) * 4
        labels = [(entry - 0x40, "T__hyp_idmap_text_start"),
                  (entry + size + 0x20, "T__hyp_idmap_text_end")]
        if not anonymous:
            labels.append((entry, "T" + name))
        data = make_image(start, contexts=True, extra_symbols=labels,
                          symbol_prefixes=("T__hyp_idmap_text_", "T__kvm_nvhe_"))
        struct.pack_into(f"<{len(words) + 3}I", data, entry - 4,
                         NOP if case == "inner" else 0xD69F03E0, *words, ADD, RET)
        if case != "unpatched":
            record, repl = start + CONTEXT_TABLE_OFFSET, start + REPLACEMENT_OFFSET + 80
            struct.pack_into("<i", data, record, site - record)
            struct.pack_into("<I", data, repl,
                             0xB24000A5 if direct or case == "wrong-cnp" else 0xB2400084)
        path = folder / ("switch.elf" if case == "elf" else "switch.Image")
        opts = [str(path)]
        if case == "elf":
            data = linked_elf(data, start, base, contexts=True, extra_symbols=[
                (name, 0x12, 1, entry, size)])
        else:
            opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
        path.write_bytes(data)
        valid = case in ("plain", "anonymous", "direct", "elf")
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        extent = next((r["size"] for r in rows if int(r["addr"], 16) == base + entry), 0)
        if valid:
            assert extent == size, (case, extent)
        for source in kernel_sources(neverd, opts, base + entry, output):
            if not valid:
                assert "naked" not in source, (case, source)
                continue
            assert "__attribute__((naked))" in source and "__builtin_trap" not in source, source
            args = re.search(r"naked\)\) void \w+\(([^)]*)\) \{", source)
            assert args and args[1].count("uint64_t") == (3 if direct else 2), source
            assert ("ret x2" if direct else "ret x1") in source, source
            assert ("mov sp, x1" if direct else "mov sp, x0") in source, source
            assert ".altinstructions" in source and "ttbr0_el2" in source.lower(), source


def check_nvhe_handoff(neverd, folder):
    # A call to the identity mapping cannot return to LR when the supplied
    # continuation restores the host. The independent error edge still lands
    # at BLR + 4 and must return 7. Neither the C caller nor the continuation
    # has a symbol; change one fact at a time to invalidate the proof.
    start, leave, switch, slot = 0x2400, 0x800, 0x400, 0xE00
    restore = leave + 100
    enter, trap = restore + 76, restore + 88
    service, caller, final = 0x980, 0xA00, 0xB40
    path = folder / "handoff.Image"
    table, repl = start + CONTEXT_TABLE_OFFSET, start + REPLACEMENT_OFFSET
    for case in ("params", "direct", "clobber", "wrong-target", "no-offset",
                 "wrong-continuation", "returning", "wrong-service", "bypass"):
        direct = case == "direct"
        base = 0x870000 if direct else 0x420000
        switch_code, cnp = switch_pgd_words(switch, case)
        labels = [(switch, "T__kvm_nvhe___pkvm_init_switch_pgd"),
                  (switch + len(switch_code) * 4, "Tafter_switch"),
                  (leave - 16, "T__hyp_text_start"), (final + 32, "T__hyp_text_end"),
                  (slot, "D__kvm_nvhe_hyp_physvirt_offset"), (slot + 8, "Dafter_delta")]
        for at, name in ((leave, "T__host_exit"), (restore, "t__host_enter_restore_full"),
                         (restore + 16, "t__host_enter_for_panic"),
                         (restore + 64, "t__host_enter_without_restoring"),
                         (enter, "T__host_enter"), (trap, "Thandle_trap")):
            labels.append((at, name[0] + "__kvm_nvhe_" + name[1:]))
        data = make_image(start, contexts=True, extra_symbols=labels,
                          symbol_prefixes=("T__kvm_nvhe_", "t__kvm_nvhe_", "T__hyp_text_"),
                          extra_records=[(cnp, repl + 80, 15, 4)])
        struct.pack_into("<Q", data, 16, 0x4000)

        def words(at, seq):
            struct.pack_into(f"<{len(seq)}I", data, at, *seq)

        words(switch, switch_code)
        words(leave, host_frame_words([BTI], [], restore, trap, restore))
        struct.pack_into("<iiHBB", data, table, enter - 8 - table, repl - (table + 4), 37, 8, 8)
        words(repl, [0xD50330FF, NOP])
        words(repl + 80, [0xB24000A5 if direct else 0xB2400084])
        # Load five host arguments from the saved context. SXTW the result.
        words(service, [PACIASP, 0xA9BE7BFD, 0xF9000BF3, 0x910003FD, 0xAA0003F3,
                        0xF9400400, 0xA9410A61, 0xF9401263,
                        NOP if case == "wrong-service" else 0xB9402A64,
                        branch(service + 36, caller) | 1 << 31, 0x93407C08, 0xF9000668,
                        0xF9400BF3, 0xA8C27BFD, AUTIASP, RET])
        addr = switch + (4 if case == "wrong-target" else 0)
        delta = slot + (8 if case == "no-offset" else 0)
        cont = 2 if direct or case == "wrong-continuation" else 1
        # ADRP/ADD X9; ADRP/LDR X10; ADD X9,X9,X10; ADRP/ADD X1 or X2.
        words(caller, [PACIASP, PUSH_LR,
                       cbz_w1(caller + 8, caller + (44 if case == "bypass" else 48)),
                       0x90000009, 0x91000129 | addr << 10,
                       0x9000000A, 0xF940014A | (delta // 8) << 10, 0x8B0A0129,
                       0x90000000 | cont, 0x91000000 | final << 10 | cont << 5 | cont,
                       0x2A1F03E9 if case == "clobber" else NOP,
                       0xD63F0120, 0x528000E0, POP_LR, AUTIASP, RET])  # BLR X9; MOV W0,#7
        words(final, [PACIASP, PUSH_LR,
                      RET if case == "returning" else branch(final + 8, enter) | 1 << 31])
        path.write_bytes(data)
        opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        sizes = {int(r["addr"], 16) - base: r["size"] for r in rows}
        if case not in ("params", "direct"):
            assert sizes.get(final) != 12, (case, sizes)
            continue
        assert (sizes.get(service), sizes.get(caller), sizes.get(final)) == (64, 64, 12), sizes
        for source in kernel_sources(neverd, opts, base + caller, folder / "handoff.c"):
            assert "__builtin_trap" not in source and "return 7;" in source, source
            signature = re.search(r"void \(\*\)\(([^)]*)\)", source)
            assert signature and signature[1].count("uint64_t") == (3 if direct else 2), source


def check_mte_user_copy(neverd, folder):
    # LDG reads X4 to preserve its non-tag bits. UBFX keeps just the new
    # tag. The caller passes the two pointers and count, not X3 and X4.
    start, base = 0x1800, 0x650000
    caller, copy, table = 0x300, 0x400, 0x700
    output = folder / "tags.c"
    for case in ("flat", "elf", "missing"):
        elf, proven = case == "elf", case != "missing"
        path = folder / ("tags.elf" if elf else "tags.Image")
        # The unproved case stores bits of the incoming X4 as well.
        extract = 0xD378EC84 if proven else 0xD374EC84
        code = [0xAA0003E3, 0xB4000102, 0xD9600024, extract, 0x38000804,
                0x91000400, 0x91004021, 0xF1000442, 0x54FFFF41, 0xCB030000, RET]
        size = len(code) * 4
        call = [BTI, PUSH_LR, branch(caller + 8, copy) | 1 << 31, POP_LR, RET]
        name = "mte_copy_tags_to_user"
        labels = [(caller, "Tread_tags", 4 * len(call)), (copy, "T" + name, size),
                  (copy + size, "Tafter_tags", 4)]
        if proven:
            labels.extend([(table, "R__start___ex_table", 0),
                           (table + (12 if elf else 8), "R__stop___ex_table", 0)])
        data = make_image(start, contexts=True,
                          extra_symbols=[(at, label) for at, label, _ in labels],
                          symbol_prefixes=("Tmte_copy_tags_",))
        struct.pack_into("<5I", data, caller, *call)
        struct.pack_into("<12I", data, copy, *code, RET)
        struct.pack_into("<iiHH", data, table, copy + 16 - table,
                         copy + 36 - (table + 4), 2, 0x3FF)
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=[
            (s[1:], 0x12 if n else 0x10, 1, at, n) for at, s, n in labels]) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        for text in kernel_sources(neverd, opts, base + copy, output):
            if not proven:
                assert "__ex_table" not in text and "arg4" in text, text
                continue
            assert re.search(rf"uint64_t {name}\([^,]+,[^,]+,\s*uint64_t \w+\)", text), text
            assert "__ex_table" in text and "__builtin_trap" not in text, text
            assert "ldg x4, [x1]" in text and "ubfx x4, x4" in text and "sttrb w4" in text, text
        if not proven:
            continue
        for text in kernel_sources(neverd, opts, base + caller, output):
            assert name + "(" in text and "bad source call" not in text, text
            assert "__builtin_trap" not in text and "no recovered" not in text, text
        # The joint projection must not silently replace the call with a
        # zero on a conflict between its prototype and the selected body.
        subprocess.run([neverd, "decompile", *opts, f"--func={base + caller:#x}",
                        "--callees", "-o", str(output)], check=True)
        text = output.read_text()
        assert "bad source call" not in text and "__builtin_trap" not in text, text
        assert text.count(name + "(") >= 2 and "__ex_table" in text, text


def check_inline_fixups(neverd, folder):
    # All addresses are rebased. Keep the fault PC, fields and exact
    # continuation independent of the compiler's new register allocation.
    start, base = 0x2A0, 0x880000
    fn, handler, table = (start + n for n in (0x40, 0x140, 0x1B0))
    pc = fn + 8
    for op, insn, typ, fields, jumps, result in (
            ("gcssttr", 0xD91F1C01, 2, 0x3E8, False, False),
            ("ldr", 0xF9400009, 3, 0x128, False, True),
            ("strh", 0x79000001, 3, 0x3FF, True, False),
            ("ldr", 0xF9400009, 4, 9, False, True),
            ("ldr", 0xF9400009, 5, 9, False, True),
            ("ldr", 0xF9400009, 5, 41, False, True),
            ("ldr", 0xF9400009, 0, 0, False, True),
            ("ic ivau", 0xD50B7520, 2, 0x3E8, True, False),
            ("ldxr", 0x885F7C09, 2, 0x3E8, True, True),
            ("stlxr", 0x8809FC01, 2, 0x3E8, True, True),
            ("ldxr", 0x885F7C09, 0, 0, True, True),
            ("stlxr", 0x8809FC01, 2, 0x3E9, True, True),
            ("stlxr", 0x8809FC01, 0, 0, True, True),
            ("ldxr", 0x885F7C0A, 0, 0, True, True)):
        end = table + (12 if typ else 8)
        syms = [(fn, "checked"), (fn + 32, "next_fn"), (table, "__start___ex_table"),
                (end, "__stop___ex_table")]
        if not typ:
            syms.extend([(handler, "__entry_tramp_text_end"), (table, "_etext")])
        data = make_image(start, contexts=True)
        # The shared cases use W9 for both STLXR status and the error
        # on exception. The failure edge reads W9, not the full X view.
        shared = op == "stlxr" and (fields == 0x3E9 or not typ)
        struct.pack_into("<8I", data, fn, BTI, 0x2A1F03E8, insn,
                         0x8B080120 if result else 0xAA0803E0, RET,
                         0x2A0903E0 if shared else 0xAA0803E0, RET, NOP)
        if insn == 0x885F7C0A:
            # Legacy LDXR: both W aliases have uses, including a supplied
            # error register. Its zero-extension changes the number of IR
            # operations before the guard, never the scope of the load.
            struct.pack_into("<3I", data, fn + 12, 0x0B080140, RET, 0x2A0803E0)
        target = pc + (12 if jumps else 4)
        if typ:
            struct.pack_into("<iiHH", data, table, pc - table, target - (table + 4), typ, fields)
        else:
            # Legacy load_unaligned_zeropad or a supplied-register error.
            fixup = ([0x927DF00A, 0xF9400149, 0x9240080A, 0xD37DF14A, 0x9ACA2529]
                     if op == "ldr" else [0x2A0103E9 if shared else 0x2A0103E8])
            fixup.append(branch(handler + 4 * len(fixup), target))
            struct.pack_into(f"<{len(fixup)}I", data, handler, *fixup)
            struct.pack_into("<ii", data, table, pc - table, handler - (table + 4))
        labels = [(n, 0x12 if a in (fn, fn + 32) else 0x10, 1, a,
                   28 if a == fn else 0) for a, n in syms]
        path = folder / "faults.vmlinux"
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=labels))
        for text in kernel_sources(neverd, [str(path)], base + fn, folder / "inner.c"):
            if fields == 41:  # wrong base register for LDR
                assert "__ex_table" not in text, text
                continue
            assert text.count("__ex_table") == 1 and "__builtin_trap" not in text, (op, text)
            assert (("gcssttr x1, [x0]" if op == "gcssttr" else "661: " + op) in text), text
            if shared and typ:
                assert re.search(r"0x(?:F{8})?FFFFFFF2|4294967282|-14\b", text, re.I), text
            if typ in (4, 5):
                assert f".hword {typ}, 1" in text, text
                assert '__asm__("x0")' in text and '__asm__("x1")' in text, text
            elif typ:
                assert f".hword {typ}, 1023" in text, text
            else:
                assert ".pushsection .fixup" in text, text
                if op == "ldr":
                    assert "#-8" in text and "lsr %x0" in text, text


def check_exception_graph(neverd, opts, base, entry, expected):
    graph = json.loads(subprocess.check_output(
        [neverd, "cfg", *opts, f"--func={base + entry:#x}", "--json"]))
    starts = {n["id"]: int(n["start"], 16) - base for n in graph["nodes"]}
    ends = {starts[n["id"]]: int(n["end"], 16) - base for n in graph["nodes"]}
    edges = [(starts[e["from"]], starts[e["to"]], e["type"]) for e in graph["edges"]]
    assert sorted((a, b) for a, b, t in edges if t == "exception") == sorted(expected), graph
    for pc, fixup in expected:
        assert ends[pc] == pc + 4 and fixup in ends, graph
        assert (pc, pc + 4, "unconditional") in edges, graph
        assert not any(a == pc and b == fixup and t != "exception"
                       for a, b, t in edges), graph
    return ends


def check_user_exceptions(neverd, folder):
    # Pre-typed kernels keep the fault-only return after trampoline text,
    # not between the user access and the next function. Newer kernels
    # place it locally and add two 16-bit fields to every table record.
    start, base = 0x220, 0x510000
    clear, successor, out, table = (start + n for n in (0x40, 0x60, 0x140, 0x1B0))
    output = folder / "fault.c"

    def fixture(typed, elf, case):
        path = folder / ("fault.vmlinux" if elf else "fault.Image")
        stride = 12 if typed else 8
        nested = case == "nested"
        end = table + (3 if nested else 2) * stride
        fix = clear + 20 if typed else out
        size = 28 if typed else 20
        symbols = [(clear, "T__arch_clear_user"), (successor, "Tnext_helper"),
                   (table, "R__start___ex_table"), (end, "R__stop___ex_table")]
        if not typed:
            symbols.extend([(out, "T__entry_tramp_text_end"), (table, "T_etext")])
        if case == "duplicate-bound":
            symbols.append((table + 4, "R__start___ex_table"))
        data = make_image(start, contexts=True, extra_symbols=symbols)
        struct.pack_into("<5I", data, clear, BTI, 0xF800081F, 0x3800081F, 0xD2800000, RET)
        struct.pack_into("<2I", data, fix, 0xAA0103E0, RET)  # mov x0, x1; ret
        if nested:
            # The out-of-line handler has its own faultable byte load.
            struct.pack_into("<3I", data, fix, 0x38400803, 0xAA0103E0, RET)
            struct.pack_into("<ii", data, table + 16, fix - (table + 16),
                             fix + 8 - (table + 20))
        if case == "typed-store":
            # STTR W2,[X0] also has a lifted data-flow guard. Show just
            # one fault arm, not the same target as both true and exception.
            # Initialize the zero locally. Reading a live-in W2 instead
            # would contradict the two-argument clear-user interface.
            struct.pack_into("<II", data, clear, 0x2A1F03E2, 0xB8000802)
        struct.pack_into("<2I", data, successor, BTI, RET)
        if case == "empty-patch":
            # A valid pair of empty macro expansions has no callback
            # and must not suppress the owning exception table.
            record = start + CONTEXT_TABLE_OFFSET
            struct.pack_into("<iiHBB", data, record, clear + 12 - record,
                             start + REPLACEMENT_OFFSET - (record + 4), 42, 0, 0)
        # Reverse order and put the field-relative offsets at a nonzero base.
        for i, pc in enumerate((clear + 8, clear + 4)):
            at = table + i * stride
            target = fix
            if not i:
                if case == "duplicate":
                    pc = clear + 4
                elif case == "unaligned":
                    pc += 1
                elif case == "replacement":
                    target = start + REPLACEMENT_OFFSET + 80
                elif case == "foreign":
                    target = successor
                elif case == "table":
                    target = table
            struct.pack_into("<ii", data, at, pc - at, target - (at + 4))
            if typed:
                struct.pack_into("<HH", data, at + 8, 2, 0x3FF)
        opts = [str(path)]
        if elf:
            labels = [(n[1:], 0x12 if a in (clear, successor) else 0x10, 1, a,
                       size if a == clear else 8 if a == successor else 0) for a, n in symbols]
            data = linked_elf(data, start, base, contexts=True, extra_symbols=labels)
        else:
            opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
        path.write_bytes(data)
        valid = case in ("valid", "empty-patch", "nested", "typed-store")
        if valid:
            rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
            entries = {int(row["addr"], 16) - base: row for row in rows}
            assert entries[clear]["size"] == size, entries[clear]
            assert successor in entries and fix not in entries, entries
            expected = [(clear + 4, fix), (clear + 8, fix)]
            if nested:
                expected.append((fix, fix + 8))
            ends = check_exception_graph(neverd, opts, base, clear, expected)
            assert successor not in ends and max(ends.values()) == fix + (12 if nested else 8)
        elif case in ("foreign", "duplicate", "replacement"):
            check_exception_graph(neverd, opts, base, clear, [])
        for text in kernel_sources(neverd, opts, base + clear, output):
            if not valid:
                assert "__ex_table" not in text, (case, text)
                continue
            if case == "empty-patch":
                assert ".hword 42" in text and ".byte 0, 0" in text, text
                assert "__neverd_aarch64_code_" not in text, text
            assert re.search(r"uint64_t\s+__arch_clear_user\([^,]+,\s*uint64_t\s+\w+\)", text), text
            assert "__ex_table" in text and "__builtin_trap" not in text, text
            assert ("sttr w2" if case == "typed-store" else "sttr xzr") in text, text
            assert "sttrb wzr" in text and "mov x0, x1" in text, text
            assert len(re.findall(r"\bret\b", text)) == 2, text
            table_text = text.split(".pushsection __ex_table", 1)[1].split(".popsection", 1)[0]
            fields = re.findall(r"\.long (\.L\w+)\+(\d+) - \.", table_text)
            offsets = [4, 20 if typed else 0, 8, 20 if typed else 0]
            if nested:
                offsets.extend([0, 8])
                assert "ldtrb w3" in text, text
            assert [int(offset) for _, offset in fields] == offsets, text
            assert len({label for label, _ in fields}) == (1 if typed else 2), text
            assert (".pushsection .fixup" in text) != typed, text
            assert text.count(".hword 2, 1023") == (2 if typed else 0), text

    for typed in (False, True):
        for elf in (False, True):
            fixture(typed, elf, "valid")
        fixture(typed, False, "empty-patch")
        fixture(typed, False, "typed-store" if typed else "nested")
        for case in ("duplicate", "unaligned", "replacement", "foreign", "table", "duplicate-bound"):
            fixture(typed, False, case)


def check_guest_frame(neverd, folder):
    # These are global entry points into one assembler function, not local
    # fault labels. Unmatched EL2 exceptions enter the ELR-restore path.
    start = 0x220
    caller, debug = 0x140, 0x168
    owner, table = start + 0x34, start + 0x1B0
    restore, panic, leave = owner + 40, owner + 64, owner + 144
    site, fixup, end = leave + 40, leave + 52, leave + 80
    output = folder / "guest-frame.c"
    for elf, prefix, base in ((False, "", 0x531000), (True, "__kvm_nvhe_", 0x680000)):
        path = folder / ("guest.elf" if elf else "guest.Image")
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        for case in ("wrong-elr", "foreign", "valid"):
            elr = "__guest_exit_restore_elr_and_panic"
            run = prefix + "__kvm_vcpu_run" if prefix else "__kvm_vcpu_run_vhe"
            labels = [(run, 0x12, 1, caller, 40),
                      (prefix + "__debug_switch_to_guest", 0x12, 1, debug, 8),
                      ("after_debug", 0x12, 1, debug + 8, 4),
                      (prefix + "__guest_enter", 0x12, 1, owner, end - owner),
                      (("" if prefix else "__kvm_nvhe_") + elr if case == "foreign"
                       else prefix + elr, 0x10, 1, restore, 0),
                      (prefix + "__guest_exit_panic", 0x10, 1, panic, 0),
                      (prefix + "__guest_exit", 0x10, 1, leave, 0),
                      (prefix + "abort_guest_exit_start", 0, 1, site, 0),
                      (prefix + "abort_guest_exit_end", 0, 1, site + 4, 0),
                      ("__start___kvm_ex_table", 0x10, 1, table, 0),
                      ("__stop___kvm_ex_table", 0x10, 1, table + 16, 0)]
            data = make_image(start, contexts=True, extra_symbols=[
                (at, ("T" if typ else "t") + name) for name, typ, _, at, _ in labels])
            # Both calls take the same vcpu. Save the 64-bit exit reason
            # after the host resumes; only the latter call produces it. The
            # wrapper returns its low word, not the full stored value.
            struct.pack_into("<10I", data, caller, BTI, 0xA9BF7BF3, 0xAA0003F3,
                             branch(caller + 12, debug) | 1 << 31, 0xAA1303E0,
                             branch(caller + 20, owner) | 1 << 31, 0xF9000260,
                             0x2A0003E0, 0xA8C17BF3, RET)
            struct.pack_into("<3I", data, debug, 0xB900081F, RET, RET)
            words = guest_frame_words(panic, end, elr=True, wrong_elr=case == "wrong-elr")
            # The external panic branch reaches an unlabelled, signed C
            # frame. The naked continuation must not inherit PAC or SCS.
            words.extend((PACIASP, PUSH_SCS, PUSH_LR, 0xD28000E0,
                          branch(end + 16, end + 36) | 1 << 31, POP_LR, POP_SCS,
                          AUTIASP, RET, RET))
            struct.pack_into(f"<{len(words)}I", data, owner, *words)
            for pos, pc in ((table, site), (table + 8, site + 4)):
                struct.pack_into("<ii", data, pos, pc - pos, fixup - (pos + 4))
            path.write_bytes(linked_elf(data, start, base, contexts=True,
                                        extra_symbols=labels) if elf else data)
            listing = subprocess.check_output([neverd, "funcs", *opts, "--json"], text=True)
            entries = {int(row["addr"], 16) - base: row for row in json.loads(listing)}
            if case != "valid":
                assert restore not in entries or entries[restore]["size"] != 24, case
                assert entries[owner]["size"] == (end - owner if elf else restore - owner)
                continue
            for at, size in ((owner, end - owner), (restore, 24), (panic, 80),
                             (leave, end - leave)):
                assert entries[at]["size"] == size, (at, entries[at])
            ends = check_exception_graph(neverd, opts, base, owner,
                                         [(site, fixup), (site + 4, fixup)])
            assert {restore, panic, leave} <= ends.keys() and ends[fixup] == end, ends
            for text in kernel_sources(neverd, opts, base + restore, output):
                assert re.search(rf"\bvoid {prefix}{elr}\((?:void)?\)", text), text
                assert "msr ELR_EL2, x0" in text, text
                assert f"b __neverd_aarch64_code_{base + panic:x}" in text, text
                assert f"adrp x1, __neverd_aarch64_page_{base:x}" in text, text
            for text in kernel_sources(neverd, opts, base + panic, output):
                assert f"b __neverd_aarch64_code_{base + end:x}" in text, text
                assert f"b __neverd_aarch64_code_{base + leave:x}" in text, text
                assert "shadow_call_stack" not in text and "branch-protection=" not in text, text
            for text in kernel_sources(neverd, opts, base + owner, output):
                assert "_Noreturn" not in text, text
                assert re.search(rf"\buint64_t {prefix}__guest_enter\([^,()]+\)", text), text
                assert "msr ELR_EL2, x0" in text and "__kvm_ex_table" in text, text
                assert f"b __neverd_aarch64_code_{base + end:x}" in text, text
                assert f"b __neverd_aarch64_code_{base + restore:x}" not in text, text
            for text in kernel_sources(neverd, opts, base + caller, output):
                assert re.search(rf"\bint32_t {run}\([^,()]*kvm_vcpu[^,()]*\)", text), text
                assert f"void {prefix}__debug_switch_to_guest(" in text, text
                assert f"uint64_t {prefix}__guest_enter(" in text, text
                assert "__builtin_trap" not in text and "bad source call" not in text, text
                assert re.search(r"\*\((?:u?int64_t|uintptr_t)\s*\*\).*? =", text), text
            subprocess.run([neverd, "decompile", *opts, f"--func={base + caller:#x}",
                            "--callees", "-o", str(output)], check=True)
            text = output.read_text()
            assert "__kvm_ex_table" in text and "bad source call" not in text, text
            assert re.search(rf"\bint32_t {run}\([^,()]*kvm_vcpu[^,()]*\)", text), text
            assert "__builtin_trap" not in text and "_Noreturn" not in text, text
            reason = re.search(rf"(\w+) = (?:\(uint64_t\)\()?{prefix}__guest_enter\(", text)
            assert reason and re.search(rf"\*\(u?int64_t \*\).* = {reason[1]};", text), text


def check_warning_spill(neverd, folder):
    # Load a byte, spill X14, call a helper, optionally WARN, then reload
    # and shift X8. CMP W8 alone cannot bound a table indexed by X8.
    start, entry, bugs = 0x1800, 0x500, 0x900
    for case in ("unique", "duplicate", "stale", "debug", "escaped", "below_sp"):
        count = 2 if case == "duplicate" else 1
        labels = [(entry, "Twarn_spill"), (entry + 108, "thelper"),
                  (entry + 116, "Tafter_table"), (bugs, "D__start___bug_table"),
                  (bugs + 8 * count, "D__stop___bug_table")]
        data = make_image(start, extra_symbols=labels)
        struct.pack_into("<II", data, 0, branch(0, entry) | (1 << 31), RET)
        arg = 0x910023E0 if case == "escaped" else 0xAA1F03E0  # SP+8 or zero
        trap = 0xD43E0000 if case == "debug" else 0xD4210000
        body = [BTI, 0xF81E0FFE, 0x3940002E, 0xF90007EE, arg, 0x94000016,
                0xB4000043, trap, 0xF94007EB, 0xD344FD68, 0x71000D1F, 0x540001C8,
                0x1000020A, 0x1000008B, 0x38686949, 0x8B09096B, 0xD61F0160]
        if case == "below_sp":
            # STUR/LDUR at SP-8. Remove BL so only the resumed exception
            # could overwrite this out-of-frame slot.
            body[3], body[5], body[8] = 0xF81F83EE, 0xD503201F, 0xF85F83EB
        for i in range(4):
            body += [0x52800000 | ((i + 3) << 5),
                     branch(entry + 72 + i * 8, entry + 100)]
        body += [0xF84207FE, RET, RET, 0x06040200, RET]
        struct.pack_into("<30I", data, entry, *body)
        for i in range(count):
            table = bugs + i * 8
            pc = entry + (32 if case == "stale" else 28)
            struct.pack_into("<iHH", data, table, pc - table, 0x903, 0)
        symbols = [("warn_spill", 0x12, 1, entry, 108), ("helper", 0x12, 1, entry + 108, 4),
                   ("__start___bug_table", 0x10, 1, bugs, 0),
                   ("__stop___bug_table", 0x10, 1, bugs + count * 8, 0)]
        for base in (0, 0x610000):
            path = folder / ("warn.elf" if base else "warn.Image")
            path.write_bytes(linked_elf(data, start, base, extra_symbols=symbols)
                             if base else data)
            opts = [str(path)] if base else [str(path), "--loader=binary", "--processor=aarch64"]
            graph = json.loads(subprocess.check_output(
                [neverd, "cfg", *opts, f"--func={base + entry:#x}", "--json"]))
            starts = {int(node["start"], 16) - base - entry for node in graph["nodes"]}
            targets = {68, 76, 84, 92}
            if case != "unique":
                assert not targets & starts, (case, starts)
                continue
            assert targets <= starts, (case, starts)
            for text in kernel_sources(neverd, opts, base + entry, folder / "warn.c"):
                assert "brk #0x800" in text and "indirect targets not proved" not in text, text


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", required=True)
    neverd = parser.parse_args().neverd
    with tempfile.TemporaryDirectory() as directory:
        folder = Path(directory)
        check_boot_labels(neverd, folder)
        check_boot_stops(neverd, folder)
        check_guest_frame(neverd, folder)
        check_mte_page_tags(neverd, folder)
        check_linker_memory_patch(neverd, folder)
        check_kernel_sync_word(neverd, folder)
        check_exception_boundaries(neverd, folder)
        check_kpti_entries(neverd, folder)
        check_secondary_holding_pen(neverd, folder)
        check_el1_exception_frame(neverd, folder)
        check_typed_frame_boundaries(neverd, folder)
        check_typed_register_pair(neverd, folder)
        check_padding_nop(neverd, folder)
        check_shared_pan(neverd, folder)
        check_kvm_shared_exits(neverd, folder)
        check_mutable_offsets(neverd, folder)
        check_dummy_trampoline(neverd, folder)
        check_sdei_resume(neverd, folder)
        check_firmware_frames(neverd, folder)
        check_pstate_alternatives(neverd, folder)
        check_release_alternatives(neverd, folder)
        check_nvhe_switch_pgd(neverd, folder)
        check_nvhe_handoff(neverd, folder)
        check_mte_user_copy(neverd, folder)
        check_user_exceptions(neverd, folder)
        check_warning_spill(neverd, folder)
        check_translation_exception(neverd, folder)
        check_user_memory_faults(neverd, folder)
        check_inline_fixups(neverd, folder)
        check_assembly_extents(neverd, folder)
        check_resume_extents(neverd, folder)


if __name__ == "__main__":
    main()
