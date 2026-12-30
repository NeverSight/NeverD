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
TABLE_OFFSET, REPLACEMENT_OFFSET, RECORD_COUNT = 0x340, 0x2C0, 11
CONTEXT_TABLE_OFFSET, RECOVERY_TABLE_OFFSET = 0x580, 0x640
DSB_ISHST, ISB, CVAU, ZVA = 0xD5033A9F, 0xD5033FDF, 0xD50B7B20, 0xD50B7420
PUSH_LR, POP_LR = 0xA9BF7BFD, 0xA8C17BFD
PACIASP, AUTIASP = 0xD503233F, 0xD50323BF
PUSH_SCS, POP_SCS = 0xF800865E, 0xF85F8E5E
BANNER_OFFSET, LAST_HELPER_OFFSET = 0x80, 0x280

VOID_HELPERS = (
    ("sync_icache_aliases", 0x1C0),
    ("__sync_icache_dcache", 0x1E0),
    ("clear_page", 0x200),
    ("copy_page", 0x210),
    ("copy_highpage", 0x220),
    ("copy_user_highpage", 0x230),
    ("check_and_switch_context", 0x240),
    ("__apply_alternatives", 0x250),
    ("copy_to_user_page", LAST_HELPER_OFFSET),
)

ADDITIONAL_SYMBOLS = (
    ("__clean_dcache_area_pou", 0xC0, 24),
    ("invalidate_icache_range", 0xE0, 24),
    ("pick_sequence", 0x100, 24),
    ("optionally_call", 0x120, 24),
    ("barrier_break", 0x140, 16),
    ("conditionally_forward", 0x160, 20),
    ("return_added", 0x180, 12),
    ("optionally_return", 0x1A0, 20),
    ("notify_caller", 0x290, 20),
    ("arm64_notify_segfault", 0x2A8, 16),
)

CONTEXT_SYMBOLS = (
    ("ret_to_user", 0x320, 0x34),
    ("finish_ret_to_user", 0x330, 0),
    ("work_pending", 0x340, 0),
    ("work_pending", 0x360, 12),
    ("tramp_exit_compat", 0x380, 0x40),
    ("__arm_smccc_smc", 0x3C0, 0x30),
    ("__arm_smccc_hvc", 0x3F0, 0x30),
    ("context_end", 0x420, 4),
    ("exception_restore", 0x430, 0x2C),
    ("exception_helper", 0x444, 4),
    ("init_kernel_el", 0x460, 16),
    ("boot_mode_caller", 0x480, 24),
    ("cpu_logical_map", 0x4A0, 20),
    ("cpu_resume", 0x4C0, 24),
    ("kvm_skip_instr32", 0x4E0, 12),
    ("smccc_status", 0x500, 56),
    ("__stack_chk_fail", 0x540, 4),
    ("guarded_caller", 0x544, 16),
    ("after_guarded_caller", 0x554, 8),
    ("calls_skip_instr32", 0x560, 32),
)


def cbz_w1(site, target):
    return 0x34000001 | ((((target - site) // 4) & 0x7FFFF) << 5)


def add_w0(value):
    return 0x11000000 | (value << 10)


def branch(site, target):
    return 0x14000000 | (((target - site) // 4) & 0x3FFFFFF)


def make_image(start, *, magic=True, overlap=False, bad_index=False, percpu=False,
               version="5.10.0", contexts=False, recovery=False,
               modern_kallsyms=False, indexed_kallsyms=False, bad_sequence=False,
               extra_symbols=(), symbol_prefixes=(), layout="relative", text_only=False,
               boot_entry=None, total_symbols=None):
    """Write a flat Image with embedded kallsyms and linked alt_instr records."""
    table_offset = (RECOVERY_TABLE_OFFSET if recovery else
                    CONTEXT_TABLE_OFFSET if contexts else TABLE_OFFSET)
    data = bytearray(start + table_offset + (0x1A0 if recovery else 0xC0))
    if magic:
        struct.pack_into("<I", data, 0x38, 0x644D5241)
    banner = f"Linux version {version} (fixture)\n\0".encode()
    data[BANNER_OFFSET:BANNER_OFFSET + len(banner)] = banner

    def words(offset, *instructions):
        struct.pack_into("<" + "I" * len(instructions), data, offset, *instructions)

    entry, fallback, owner = start, start + 4, start + 0x20
    number, switch, dispatch = start + 0x40, start + 0x60, start + 0x80
    table, replacement = start + table_offset, start + REPLACEMENT_OFFSET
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
    pou, status, sequence, call, trap, transfer, target, early, caller, notify = (
        start + offset for _, offset, _ in ADDITIONAL_SYMBOLS
    )
    words(pou, BTI, NOP, NOP, CVAU, DSB, RET)
    words(status, BTI, NOP, NOP, NOP, 0x128001A0, RET)  # mov w0, #-14
    words(sequence, BTI, add_w0(1), cbz_w1(sequence + 8, sequence + 16), add_w0(3),
          add_w0(4), RET)
    words(call, BTI, PUSH_LR, 0x52800220,
          branch(call + 12, target) | 0x80000000, POP_LR, RET)
    words(trap, BTI, 0xD4210000, add_w0(1), RET)  # brk #0x800
    words(transfer, BTI, NOP, NOP, 0x52800220, RET)
    words(target, BTI, add_w0(12), RET)
    words(early, BTI, 0x52800220, RET, 0x528003A0, RET)
    words(caller, BTI, PUSH_LR, branch(caller + 8, notify) | 0x80000000,
          POP_LR, RET)
    words(notify, BTI, add_w0(12), DSB, RET)
    for name, offset in VOID_HELPERS:
        words(start + offset, BTI, ZVA if name == "clear_page" else CVAU, ADD, RET)
    if contexts:
        (resume, finish, work, other_work, trampoline, smc, hvc, context_end,
         restore, helper, init_el, boot_caller, cpu_map, cpu_resume, skip_instr,
         smccc_status, stack_failure, guarded, after_guarded, calls_skip) = (
             start + offset for _, offset, _ in CONTEXT_SYMBOLS)
        eret = 0xD69F03E0
        # cbnz w1, work; both entries use the same exception frame.
        words(resume, cbz_w1(resume, work) | 0x01000000, NOP, NOP, NOP)
        words(finish, eret)
        words(work, 0x910003E0, 0xAA1303E1, branch(work + 8, target) | 1 << 31,
              0xF9400393, branch(work + 16, finish))
        words(other_work, BTI, add_w0(3), RET)
        displacement = (finish - trampoline) & 0x1FFFFF
        adr_x29 = 0x1000001D | (displacement & 3) << 29 | (displacement >> 2) << 5
        # adr x29, finish; ldr x30,[sp]; add sp,sp,#16; eret; dsb nsh; isb.
        words(trampoline, adr_x29, 0xF94003FE, 0x910043FF, eret, 0xD503379F, ISB)
        for entry, instruction in ((smc, 0xD4000003), (hvc, 0xD4000002)):
            # Return x0..x3 through the first stack argument and store the
            # post-call x6 through the second when the Qualcomm quirk is set.
            words(entry, BTI, instruction, 0xF94003E4, 0xA9000480, 0xA9010C82,
                  0xF94007E4, 0xB40000A4, 0xF9400089, 0xF100053F, 0x54000041,
                  0xF9000486, RET)
        words(context_end, RET)
        words(restore, BTI, cbz_w1(restore + 4, restore + 0x20),
              branch(restore + 8, helper) | 1 << 31, 0xF94003F3, eret)
        words(helper, RET)
        words(restore + 0x20, 0xF94003F3, 0x910043FF, eret)
        # BL's x30 supplies the exception return target, and w0 flows back.
        words(init_el, BTI, 0xD518403E, 0x5281C220, eret)  # msr elr_el1,x30
        words(boot_caller, BTI, PUSH_LR, branch(boot_caller + 8, init_el) | 1 << 31,
              add_w0(1), POP_LR, RET)
        words(cpu_map, BTI, PACIASP, 0x2A0003E0, AUTIASP, RET)
        # A literal data slot after the indirect tail branch is not code.
        words(cpu_resume, BTI, branch(cpu_resume + 4, init_el) | 1 << 31,
              0x58000048, 0xD61F0100, 0xFEDCBA98, 0x76543210)
        # Android common reads just vCPU state. The other declaration has
        # a separate instruction-width argument in w1.
        words(skip_instr, BTI, 0xB900001F if "-android12-" in version else 0xB9000001, RET)
        # Keep the joined SMC/HVC result in x20 across an ordinary call.
        words(smccc_status, BTI, PUSH_LR, 0xA9BF4FF4,
              cbz_w1(smccc_status + 12, smccc_status + 24),
              0xD4000002, branch(smccc_status + 20, smccc_status + 28),
              0xD4000003, 0xAA0003F4,
              branch(smccc_status + 32, cpu_map) | 1 << 31,
              0xF100029F, 0x1A9F07E0, 0xA8C14FF4, POP_LR, RET)
        words(stack_failure, branch(stack_failure, stack_failure))
        words(guarded, BTI, cbz_w1(guarded + 4, guarded + 12), RET,
              branch(guarded + 12, stack_failure) | 1 << 31)
        words(after_guarded, BTI, RET)
        words(calls_skip, BTI, 0xA9BE7BFD, 0xF9000BE1, 0x910043E0,
              branch(calls_skip + 16, skip_instr) | 1 << 31, 0x52800000,
              0xA8C27BFD, RET)
    words(replacement + 16, DSB_ISHST, RET)
    words(replacement + 24, 0x52800000, ISB, RET)  # mov w0, #0
    words(replacement + 36, add_w0(8), cbz_w1(replacement + 40, replacement + 48),
          add_w0(16))
    words(replacement + 48, NOP, NOP, 0x52800220,
          branch(replacement + 60, target), NOP)
    records = [
        (owner + 4, replacement, 37, 4), (switch + 4, replacement + 4, 9, 4),
        (dispatch + 4, replacement + 8, 13, 4), (crc + 4, replacement + 12, 11, 4),
        (pou + 4, replacement + 16, 27, 8), (status + 4, replacement + 24, 28, 12),
        (sequence + 4, replacement + 36, 5, 12), (call + 12, replacement + 48, 4, 4),
        (trap + 4, replacement + 52, 60, 4), (transfer + 4, replacement + 56, 57, 8),
        (early + 8, replacement + 64, 21, 4),
    ]
    assert len(records) == RECORD_COUNT
    if recovery:
        trap_helper = start + 0x5A0
        stored_load = trap_helper + 12
        words(trap_helper, BTI, NOP, 0xD4210000, 0xF940000B)  # brk; ldr x11,[x0]
        words(stored_load + 4, BTI, add_w0(7), RET)
        words(trap_helper + 0x20, 0xD4210000, PACIASP, ADD, RET)  # brk; paciasp
        records.append((trap_helper + 4, stored_load, 59, 4))
    if contexts:
        words(replacement + 80, 0xF94003F4)  # ldr x20,[sp]
        records = [(restore + 0x20, replacement + 80, 27, 4)]
    if overlap:
        records.append(records[0])
        records.append((sequence + 8, replacement + 64, 99, 4))
    for i, (site, repl, feature, width) in enumerate(records):
        field = table + 12 * i
        struct.pack_into("<iiHBB", data, field, site - field, repl - (field + 4),
                         feature, width, width)

    symbols = [(0, "T_text"), (BANNER_OFFSET, "Rlinux_banner"),
               (entry, "t__dma_clean_area"),
               (fallback, "T__clean_dcache_area_poc"),
               (fallback, "T__pi___clean_dcache_area_poc"),
               (owner, "T__clean_dcache_area_pop"), (number, "Treturn_cursor"),
               (switch, "Tchoose_number"), (dispatch, "Tdispatch_number"),
               (crc, "Tcrc32_le"), (software, "Wcrc32_le_base")]
    symbols.extend((start + offset, "T" + name) for name, offset, _ in ADDITIONAL_SYMBOLS)
    symbols.extend((start + offset, "T" + name) for name, offset in VOID_HELPERS)
    if contexts:
        symbols = symbols[:2]
        symbols.extend((start + offset, "t" + name) for name, offset, _ in CONTEXT_SYMBOLS)
    if recovery:
        pointer, scalar, caller, leaf = (
            start + offset for offset in (0x500, 0x510, 0x520, 0x54C)
        )
        blob = leaf + 8
        displacement = (blob + 4 - pointer) & 0x1FFFFF
        adr_x0 = 0x10000000 | (displacement & 3) << 29 | (displacement >> 2) << 5
        words(pointer, adr_x0, RET)
        words(scalar, 0xD2800000 | (blob + 4) << 5, RET)  # mov x0, #blob+4
        # No prologue or padding cue at the two-argument callee. Its x1
        # crosses the shadow stack push unchanged, alongside a new x0.
        words(caller, PACIASP, PUSH_SCS, PUSH_LR, 0xD28000E0,
              branch(caller + 16, leaf) | 1 << 31, POP_LR, POP_SCS, AUTIASP, RET)
        words(leaf - 4, RET)
        words(leaf, ADD, RET)
        words(blob, 0xDEADBEEF, 0x01020304, 0xAABBCCDD)
        schedule_caller, schedule = start + 0x570, start + 0x590
        # The existing x0 before this void call is not an argument.
        words(schedule_caller, BTI, PUSH_LR, 0xD2800320,
              branch(schedule_caller + 12, schedule) | 1 << 31,
              0xD28000E0, POP_LR, RET)
        words(schedule, RET)
        schedule_name = ("schedule$0123456789abcdef0123456789abcdef"
                         if percpu else "schedule")
        fatal, warning, bugs = start + 0x5D0, start + 0x5E0, start + 0x610
        words(fatal, BTI, 0xD4210000, 0xD2800520, RET)  # brk; mov x0, #41
        words(warning, BTI, 0xD4210000, 0xD2800560, RET)  # brk; mov x0, #43
        jump, jump_target, jumps = start + 0x5F0, start + 0x604, start + 0x6E0
        words(jump, BTI, branch(jump + 4, jump_target), NOP,
              0xD2800660, RET, 0xD4210000, 0xD28007A0, RET)  # 51 / BUG / 61
        for index, (site, key) in enumerate(((jump + 4, blob + 1), (jump + 8, blob + 8))):
            record = jumps + index * 16
            struct.pack_into("<iiq", data, record, site - record,
                             jump_target - (record + 4), key - (record + 8))
        suspend, cfi = start + 0x700, start + 0x760
        invoke, slow = suspend + 20, suspend + 36
        # Forward w0 on the fast path and spill/reload it on the CFI path.
        words(suspend, BTI, 0xA9BE7BFD, 0xD538D088, 0xF9400108,
              cbz_w1(suspend + 16, slow) & ~1, 0xAA1F03E1, 0xD63F0100,
              0xA8C27BFD, RET)
        # Clang's type ID for int (*)(unsigned int, unsigned long).
        words(slow, 0xB90013E0, 0xF9000FE8, 0xD282D540, 0xF2BDED40,
              0xF2D6D280, 0xF2E02560, 0xAA0803E1,
              branch(slow + 28, cfi) | 1 << 31, 0xF9400FE8, 0xB94013E0,
              branch(slow + 40, invoke))
        words(cfi, RET)
        version_call, version_info = start + 0x768, start + 0x780
        words(version_call, BTI, PUSH_LR,
              branch(version_call + 8, version_info) | 1 << 31, POP_LR, RET)
        words(version_info, BTI, 0x528001A0, RET)  # mov w0, #13
        reinit, call_void = start + 0x790, start + 0x7A8
        words(reinit, BTI, 0x528000E0, 0x72B8C000, 0xD4000002, RET)
        words(call_void, BTI, PUSH_LR,
              branch(call_void + 8, schedule) | 1 << 31, POP_LR, RET)
        bug_end = bugs
        for site, flags in ((fatal + 4, 0), (jump_target, 0), (warning + 4, 1)):
            if percpu:
                struct.pack_into("<iiHH", data, bug_end, site - bug_end,
                                 BANNER_OFFSET - bug_end, 99, flags)
                bug_end += 12
            else:
                struct.pack_into("<iH", data, bug_end, site - bug_end, flags)
                bug_end += 6 if flags else 8
        symbols.extend(((pointer, "Trecover_data_pointer"), (scalar, "Tscalar_value"),
                        (caller, "Trecover_forwarded_arg"),
                        (leaf, "tcallee_without_prologue"), (blob, "Dfixture_blob"),
                        (blob, "dfixture_blob_alias"),
                        (blob + 8, "Dfixture_neighbor"),
                        (schedule_caller, "Tcall_schedule"), (schedule, "T" + schedule_name),
                        (trap_helper, "Ttrap_helper"),
                        (stored_load + 4, "Tafter_trap_helper"),
                        (trap_helper + 0x20, "Ttrap_end"),
                        (trap_helper + 0x24, "Tunlisted_pac_entry"),
                        (fatal, "Tlinux_bug"), (warning, "Tlinux_warn"),
                        (jump, "Tlinux_static_branch"),
                        (suspend, "Tpsci_cpu_suspend_enter"), (cfi, "T__cfi_slowpath"),
                        (version_call, "Tforward_version"), (version_info, "Tpsci_0_2_get_version"),
                        (reinit, "Tcpu_hyp_reinit"), (call_void, "Tcall_void"),
                        (bugs, "D__start___bug_table"), (bug_end, "D__stop___bug_table"),
                        (jumps, "D__start___jump_table"), (jumps + 32, "D__stop___jump_table")))
    symbols.extend([(table, "R__alt_instructions"),
                    (table + 12 * len(records), "R__alt_instructions_end")])
    symbols.extend(extra_symbols)
    if text_only:
        # The compressed symbol table can omit the boot header and all data.
        symbols = [(at, name) for at, name in symbols
                   if name[0] in "TtWw" and name != "T_text"]
        symbols.extend([(start, "T_stext"), (start + 0x1000, "T_etext")])
        if layout == "absolute":
            symbols.append((BANNER_OFFSET, "Rlinux_banner"))
        else:
            target = start + 0x1100 if boot_entry is None else boot_entry
            symbols.append((target, "Tprimary_entry"))
            struct.pack_into("<I", data, 4, branch(4, target))
        data.extend(bytes(start + 0x1200 - len(data)))
    if total_symbols is not None:
        assert total_symbols >= len(symbols)
        symbols.extend((start, f"tgroup{i}") for i in range(total_symbols - len(symbols)))
    symbols.sort(key=lambda item: item[0])

    packed = layout == "pc-relative"
    alignment = 4 if packed else 256 if layout in ("absolute", "rela", "wide-relative") else 8

    def align():
        data.extend(bytes(-len(data) % alignment))

    if percpu:
        symbols[1:1] = [(0, f"talias{i}") for i in range(256)]
        symbols.insert(0, (0x40, "Apercpu_slot"))
    def relative_offsets():
        for offset, name in symbols:
            encoded = ~offset & 0xFFFFFFFF if percpu and name[0] != "A" else offset
            if text_only:
                encoded -= start
            data.extend(struct.pack("<I", encoded))
        align()
        data.extend(struct.pack("<Q", 0 if text_only else 0xFFFF800012000000))
        align()

    align()
    relas = bytearray()
    if layout in ("absolute", "rela"):
        link = 0xFFFF800012000000
        for offset, name in symbols:
            value = link + offset
            if layout == "rela" and not name.startswith("A"):
                relas.extend(struct.pack("<QQQ", link + len(data), 1027, value))
                value = 0
            data.extend(struct.pack("<Q", value))
        align()
    elif not modern_kallsyms and not packed:
        relative_offsets()
    data.extend(struct.pack("<I", len(symbols)))
    align()
    names = len(data)
    markers = []
    prefix_tokens = {i: prefix.encode() for i, prefix in enumerate(symbol_prefixes, 0xF0)}
    for i, (_, name) in enumerate(symbols):
        if i % 256 == 0:
            markers.append(len(data) - names)
        encoded = name.encode()
        for token, prefix in prefix_tokens.items():
            if encoded.startswith(prefix):
                encoded = bytes([token]) + encoded[len(prefix):]
                break
            # A type-only token can precede the first compressed word.
            if encoded.startswith(prefix, 1):
                encoded = encoded[:1] + bytes([token]) + encoded[1 + len(prefix):]
                break
        length = len(encoded)
        if (modern_kallsyms or indexed_kallsyms or packed) and length >= 128:
            data.extend(bytes([(length & 127) | 128, length >> 7]))
        else:
            data.append(length)
        data.extend(encoded)
    align()
    data.extend(struct.pack(f"<{len(markers)}" + ("Q" if alignment == 256 else "I"), *markers))
    align()

    def name_index():
        # A name-sorted permutation of 24-bit big-endian symbol indices.
        order = sorted(range(len(symbols)), key=lambda i: symbols[i][1][1:])
        if bad_sequence:
            order[0] = order[-1]
        for index in order:
            data.extend(index.to_bytes(3, "big"))
        align()
    if indexed_kallsyms:
        name_index()
    offsets, dictionary = [], bytearray()
    for i in range(256):
        offsets.append(len(dictionary))
        dictionary.extend(prefix_tokens.get(i, bytes([i]) if i else b""))
        dictionary.append(0)
    data.extend(dictionary)
    align()
    if bad_index:
        offsets[82] = offsets[81]
    data.extend(struct.pack("<256H", *offsets))
    if packed:
        for offset, _ in symbols:
            data.extend(struct.pack("<i", offset - len(data)))
        name_index()
    elif modern_kallsyms:
        relative_offsets()
    data.extend(relas)
    return data


def linked_elf(data, start, base, *, merge_table=False, contexts=False,
               extra_symbols=(), frame_range=None):
    """Map the same instructions in ET_EXEC, with linker bounds and ELF symbols."""
    table = start + (CONTEXT_TABLE_OFFSET if contexts else TABLE_OFFSET)
    text_offset, table_size = 0x1000, (1 if contexts else RECORD_COUNT) * 12
    image = bytearray(text_offset)
    image.extend(data[:table + table_size])
    frame_at = len(image) - text_offset
    if frame_range:
        # CIE with LR = x30, CFA = sp, followed by one PC-relative FDE.
        address, size = frame_range
        image.extend(struct.pack("<II", 16, 0) + b"\x01zR\0\x01\x7C\x1E\x01\x1B\x0C\x1F\0")
        image.extend(struct.pack("<IIiII", 16, 24, address - (frame_at + 28), size, 0))
    mapped_size = len(image) - text_offset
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
    context_names = {name for name, _, _ in CONTEXT_SYMBOLS}
    context_names.update(("_text", "linux_banner", "__alt_instructions",
                          "__alt_instructions_end"))
    context_names.update(name for name, *_ in extra_symbols)
    for name, info, shndx, offset, size in [
        ("_text", 0x10, 1, 0, 0),
        ("linux_banner", 0x11, 1, BANNER_OFFSET, 0),
        ("__dma_clean_area", 0x12, 1, start, 4),
        ("__clean_dcache_area_poc", 0x12, 1, start + 4, 20),
        ("__clean_dcache_area_pop", 0x12, 1, start + 0x20, 24),
        ("return_cursor", 0x12, 1, start + 0x40, 20),
        ("choose_number", 0x12, 1, start + 0x60, 24),
        ("dispatch_number", 0x12, 1, start + 0x80, 16),
        ("crc32_le", 0x12, 1, start + 0xA0, 16),
        ("crc32_le_base", 0x12, 1, start + 0xB0, 16),
        *((name, 0x12, 1, start + offset, size) for name, offset, size in ADDITIONAL_SYMBOLS),
        *((name, 0x12, 1, start + offset, 16) for name, offset in VOID_HELPERS if not contexts),
        *((name, 0x12 if name in {"exception_restore", "exception_helper", "boot_mode_caller",
                                  "cpu_logical_map", "kvm_skip_instr32", "smccc_status",
                                  "__stack_chk_fail", "guarded_caller", "after_guarded_caller"} else 0x00,
           1, start + offset, size)
          for name, offset, size in (CONTEXT_SYMBOLS if contexts else ())),
        ("__alt_instructions", 0x10, 2, table, 0),
        ("__alt_instructions_end", 0x10, 2, table + table_size, 0),
        *extra_symbols,
    ]:
        if contexts and name not in context_names:
            continue
        symbols.extend(struct.pack("<IBBHQQ", len(names), info, 0, shndx,
                                   base + offset, size))
        names.extend(name.encode() + b"\0")
    image.extend(bytes(-len(image) % 8))
    section(".symtab", 2, 0, 0, len(image), len(symbols), 4, 1, 8, 24)
    image.extend(symbols)
    section(".strtab", 3, 0, 0, len(image), len(names))
    image.extend(names)
    if frame_range:
        section(".eh_frame", 1, 2, base + frame_at, text_offset + frame_at,
                mapped_size - frame_at, align=4)
    section(".shstrtab", 3, 0, 0, len(image), len(section_names) + len(".shstrtab") + 1)
    image.extend(section_names)
    image.extend(bytes(-len(image) % 8))
    shoff = len(image)
    image.extend(b"".join(section_headers))
    ident = b"\x7fELF\x02\x01\x01" + bytes(9)
    struct.pack_into("<16sHHIQQQIHHHHHH", image, 0, ident, 2, 183, 1, base + start,
                     64, shoff, 0, 64, 56, 1, 64, len(section_headers), len(section_headers) - 1)
    struct.pack_into("<IIQQQQQQ", image, 64, 1, 5, text_offset, base, base,
                     mapped_size, mapped_size, 0x1000)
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

    if not elf:
        functions = subprocess.check_output([neverd, "funcs", str(path), *common, "--json"], text=True)
        by_name = {entry["name"]: entry for entry in json.loads(functions)}
        # Kallsyms' next symbol can sit after the out-of-line stores.
        assert by_name["copy_to_user_page"]["size"] <= REPLACEMENT_OFFSET - LAST_HELPER_OFFSET, by_name["copy_to_user_page"]

    sequence, replacement = start + 0x100, start + REPLACEMENT_OFFSET
    graph = json.loads(command("cfg", sequence, "--json"))
    blocks = {int(n["start"], 16): n["id"] for n in graph["nodes"]}
    edges = {(e["from"], e["to"]) for e in graph["edges"]}
    assert (blocks[base + replacement + 36], blocks[base + sequence + 16]) in edges, graph
    assert (blocks[base + replacement + 44], blocks[base + sequence + 16]) in edges, graph

    # The byte-level call tree follows separately owned BTI fallthroughs and
    # external targets reached only by the installed replacement instruction.
    for caller, callee in ((start, start + 4), (owner, start + 4),
                           (start + 0x80, number), (start + 0x160, start + 0x180)):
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
        pou = source(start + 0xC0, route)
        for effect in ("__alternative_applied", "dc cvau", "ishst"):
            assert effect in pou.lower(), pou
        assert re.search(r"\bvoid\s+__clean_dcache_area_pou\s*\(", pou), pou
        for name, offset in VOID_HELPERS:
            helper = source(start + offset, route)
            assert re.search(rf"\bvoid\s+{name}\s*\(", helper), helper
            assert ("dc zva" if name == "clear_page" else "dc cvau") in helper, helper
            assert not re.search(r"\breturn\s+[^;]+;", helper), helper
        caller = source(start + 0x290, route)
        assert re.search(r"\bvoid\s+arm64_notify_segfault\(uint64_t(?:\s+\w+)?\)",
                         caller), caller
        assert re.search(r"^\s*arm64_notify_segfault\([^,;\n]+\);", caller, re.M), caller
        status = source(start + 0xE0, route)
        assert re.search(r"\bint32_t\s+invalidate_icache_range\s*\(", status), status
        assert "__alternative_applied" in status and "isb" in status.lower(), status
        assert re.search(r"\breturn\s+[^;]+;", status), status
        call = source(start + 0x120, route)
        assert "__alternative_applied" in call and "return_added(" in call, call
        assert re.search(r"\bif\s*\(", call), call
        trap = source(start + 0x140, route)
        assert "__alternative_applied" in trap and "0x800" in trap, trap
        transfer = source(start + 0x160, route)
        assert "__alternative_applied" in transfer and "return_added(" in transfer, transfer
        early = source(start + 0x1A0, route)
        assert "__alternative_applied" in early and re.search(r"\breturn\s+[^;]+;", early), early
        selection = source(switch, route)
        assert "__alternative_applied" in selection, selection
        assert re.search(r'"i"\(\s*(?:9|0x0*9)[uUlL]*\s*\)', selection, re.I), selection
        for value in ("(?:17|0x11)", "(?:29|0x1d)"):
            assert re.search(r"\b" + value + r"\b", selection, re.I), selection

    if start == 0x140:
        original = path.read_bytes()
        for version, single in (("unknown", False), ("5.8.0", False),
                                ("5.9.0", True), ("6.12.0", True)):
            other = make_image(start, version=version, percpu=bool(base))
            if version == "5.8.0":
                struct.pack_into("<I", other, start + 0x248, 0x8B214000)  # add x0, x0, w1, uxtw
            path.write_bytes(linked_elf(other, start, base) if elf else other)
            for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
                switched = source(start + 0x240, route)
                if single:
                    assert re.search(r"\bvoid check_and_switch_context\([^,)]*\)", switched), switched
                elif version == "5.8.0":
                    assert re.search(r"\bvoid check_and_switch_context\([^,]+, "
                                     r"(?:u?int32_t|unsigned int) [^)]*\)", switched), switched
                else:
                    assert re.search(r"\breturn\s+[^;]+;", switched), switched
                if version == "6.12.0":
                    inferred = source(start + 0x250, route)
                    assert re.search(r"\breturn\s+[^;]+;", inferred), inferred
        path.write_bytes(original)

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
            if "overlap" in kwargs:
                sequence_body = source(start + 0x100, route)
                assert "__alternative_applied" not in sequence_body, sequence_body
            else:
                assert re.search(r"\breturn\s+[^;]+;", ordinary), ordinary


def check_context_registers(neverd, folder, start, base, *, elf=False):
    path = folder / ("context-vmlinux" if elf else "context-Image")
    common = [] if elf else ["--loader=binary", "--processor=aarch64",
                            f"--load-base={base:#x}"]
    def write_image(version, *, combined_return=False):
        data = make_image(start, percpu=bool(base), contexts=True, version=version)
        if combined_return:
            struct.pack_into("<II", data, start + 0x4AC, 0xD65F0BFF, NOP)
        path.write_bytes(linked_elf(data, start, base, contexts=True) if elf else data)

    write_image("5.10.209-android12-9")

    def source(offset, route):
        out = folder / "context.c"
        cmd = [neverd, "decompile", str(path), *common, *route,
               f"--func={base + start + offset:#x}", "-o", str(out)]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        assert proc.returncode == 0, (cmd, proc.stdout, proc.stderr)
        return out.read_text()

    def check_typed_return(route):
        cpu_map = source(0x4A0, route)
        assert re.search(r"\buint64_t\s+cpu_logical_map\(u?int32_t\s+\w+\)", cpu_map), cpu_map
        assert 'target("branch-protection=pac-ret+leaf")' in cpu_map, cpu_map
        assert all(text not in cpu_map for text in
                   ("pacia", "autia", "retaa", "__builtin_trap")), cpu_map

    for route in ([], ["--llvm"]):
        continuation = source(0x340, route)
        for effect in ("naked", "mov x0, sp", "mov x1, x19", "ldr x19, [x28]",
                       f"bl __neverd_aarch64_code_{base + start + 0x180:x}",
                       f"b __neverd_aarch64_code_{base + start + 0x330:x}"):
            assert effect in continuation, continuation
        assert "__builtin_trap" not in continuation, continuation
        ordinary = source(0x360, route)
        assert "naked" not in ordinary and re.search(r"\breturn\b", ordinary), ordinary
        trampoline = source(0x380, route)
        for effect in ("naked", f"adr x29, __neverd_aarch64_addr_{base + start + 0x330:x}",
                       "ldr x30, [sp]", "add sp, sp,", "eret", "dsb nsh"):
            assert effect in trampoline, trampoline
        assert "neverd_exception_return" not in trampoline, trampoline
        restore = source(0x430, route)
        assert ("naked" in restore and "ldr x19, [sp]" in restore and
                "add sp, sp," in restore and "eret" in restore), restore
        assert "cbz w1, .+16" in restore, restore
        assert f"bl __neverd_aarch64_code_{base + start + 0x444:x}" in restore, restore
        assert f".long .Lneverd_aarch64_{base + start + 0x430:x}+20 - ." in restore, restore
        assert "ldr x20, [sp]" in restore, restore
        assert "neverd_exception_return" not in restore, restore
        for name, offset in (("smc", 0x3C0), ("hvc", 0x3F0)):
            wrapper = source(offset, route)
            assert re.search(rf"\bvoid\s+__arm_smccc_{name}\s*\(", wrapper), wrapper
            assert re.search(rf"{name} #(?:0x)?0\b", wrapper), wrapper
            assert re.search(r"str x6, \[x4, #(?:0x)?8\]", wrapper), wrapper
            assert "naked" in wrapper and "stp x2, x3" in wrapper, wrapper
        boot = source(0x460, route)
        assert "naked" in boot and "eret" in boot and "_Noreturn" not in boot, boot
        caller = source(0x480, route)
        assert re.search(r"\buint32_t\s+init_kernel_el\(", caller), caller
        assert "return " in caller and "__builtin_unreachable" not in caller, caller
        check_typed_return(route)
        resume = source(0x4C0, route)
        assert f"ldr x8, __neverd_aarch64_addr_{base + start + 0x4D0:x}" in resume, resume
        assert "naked" in resume and "br x8" in resume and "fedcba98" not in resume, resume
        skip = source(0x4E0, route)
        assert re.search(r"\bvoid\s+kvm_skip_instr32\((?:struct )?kvm_vcpu\s*\*\s*\w+\)", skip), skip
        calls_skip = source(0x560, route)
        assert re.search(r"typedef struct kvm_vcpu kvm_vcpu;[\s\S]*"
                         r"void kvm_skip_instr32\(kvm_vcpu\s*\*\s*\);", calls_skip), calls_skip
        assert re.search(r"kvm_skip_instr32\(\(kvm_vcpu\s*\*\)", calls_skip), calls_skip
        status = source(0x500, route)
        assert all(effect in status for effect in ("smc #0x0", "hvc #0x0", "return ")), status
        assert "__builtin_trap" not in status, status
        guarded = source(0x544, route)
        assert "__stack_chk_fail();" in guarded and "after_guarded_caller" not in guarded, guarded

    check_typed_return(["--llvm", "--llvm-opt=O0"])
    write_image("5.10.209-android12-9", combined_return=True)
    for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
        check_typed_return(route)

    write_image("5.10.209")
    for route in ([], ["--llvm"]):
        skip = source(0x4E0, route)
        assert re.search(r"\b(?:kvm_skip_instr32|sub_[\da-fA-F]+)\([^,)]+,[^,)]+\)", skip), skip

    # Publish FP, the stripped return address and SP to distinct fields.
    # Only a pointer to the paired FP/LR record names the compiled frame.
    # A joined variable shift and a MOVK whose upper bytes never escape
    # trigger register DCE. One arm keeps signed LR in x21 until the join.
    # Both the x21 and FP restores are implicit uses at the return.
    shifted = (0xF28000E9, 0xB40000A1,  # movk x9,#7; cbz x1,other
               0xD2800015, 0xD280002A, 0xD280004B,  # x21=0, x10=1, x11=2
               0x14000003,  # b join
               0xD280006A, 0xD280008B,  # other: x10=3, x11=4
               0x9ACB214A, 0xF9000C0A, 0x79004009)  # lslv, str x10, strh w9
    for setup, recorded, body in ((0x910043FD, True, ()),
                                  (0x910043FD, True, shifted),
                                  (0x910023FD, False, ())):
        data = make_image(start, contexts=True, version="6.6.0")
        save = (0xF90013F5, 0xAA1E03F5) if body else ()  # str x21,[sp,#32]; mov x21,lr
        restore = (0xF94013F5,) if body else ()  # ldr x21,[sp,#32]
        # sub sp,sp,#64; stp fp,lr,[sp,#16]; add fp,sp,#16 (control: #8)
        words = (PACIASP, 0xD10103FF, 0xA9017BFD, *save, setup, 0xF900001D,
                 0xD50320FF, 0xF900041E, 0x910003E8, 0xF9000808,
                 *body, *restore, 0xA9417BFD, 0x910103FF, AUTIASP, RET)
        struct.pack_into("<" + "I" * len(words), data, start + 0x240, *words)
        path.write_bytes(linked_elf(data, start, base, contexts=True) if elf else data)
        for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
            snapshot = source(0x240, route)
            assert ("__builtin_frame_address(0)" in snapshot) == recorded, snapshot
            assert "__builtin_return_address(0)" in snapshot, snapshot
            assert "__builtin_trap" not in snapshot, snapshot
            assert "branch-protection=pac-ret+leaf" in snapshot, snapshot



def check_embedded_address_and_call(neverd, folder, start, base):
    path = folder / "recovery.Image"
    path.write_bytes(make_image(start, percpu=bool(base), recovery=True,
                                version="5.10.209-android12-9-fixture"))

    def source(offset, *route):
        output = folder / "recovery.c"
        subprocess.run([neverd, "decompile", str(path), "--loader=binary",
                        "--processor=aarch64", f"--load-base={base:#x}",
                        f"--func={base + start + offset:#x}", *route,
                        "-o", str(output)], capture_output=True, text=True, check=True)
        return output.read_text()

    high = source(0x500)
    assert "0xEF" in high or "0xDEADBEEF" in high, high
    assert "0xAABBCCDD" not in high, high
    llvm = source(0x500, "--llvm")
    assert "original loaded image storage" in llvm, llvm
    for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
        caller = source(0x520, *route)
        assert 'target("branch-protection=pac-ret")' in caller, caller
        assert "__has_feature(shadow_call_stack)" in caller, caller
        assert all(text not in caller for text in
                   ("pacia", "autia", "[x18]", "__builtin_trap")), caller
        target = rf"(?:sub_{base + start + 0x54C:x}|callee_without_prologue)"
        assert re.search(rf"\b{target}\([^,;\n]+,\s*[^,;\n]*\barg1\b[^,;\n]*\);",
                         caller, re.I), caller

    for route in ([], ["--llvm"]):
        scalar = source(0x510, *route)
        assert re.search(rf"\breturn\s+0x{start + 0x558:x}\s*;", scalar, re.I), scalar
        scheduled = source(0x570, *route)
        declared = re.search(r"\bvoid (schedule[\w$]*)\(void\)", scheduled)
        assert declared and f"{declared[1]}();" in scheduled, scheduled
        trap = source(0x5A0, *route)
        assert "brk #0x800" in trap and "__builtin_trap()" in trap, trap
        assert "after_trap_helper" not in trap and "no recovered" not in trap, trap
        unnamed = source(0x5C0, *route)
        assert "brk #0x800" in unnamed and "pacia" not in unnamed, unnamed
        fatal = source(0x5D0, *route)
        assert "brk #0x800" in fatal and "__builtin_unreachable()" in fatal, fatal
        assert not re.search(r"\breturn\s+(?:41|0x29)\b", fatal, re.I), fatal
        warning = source(0x5E0, *route)
        assert "brk #0x800" in warning and "__builtin_unreachable()" not in warning, warning
        assert re.search(r"\breturn\s+(?:43|0x2B)\b", warning, re.I), warning
        jump = source(0x5F0, *route)
        assert "__jump_table" in jump and "661: b 662f" in jump and "661: nop" in jump, jump
        assert "brk #0x800" in jump and "__builtin_unreachable()" in jump, jump
        assert re.search(r"\breturn\s+(?:51|0x33)\b", jump, re.I), jump
        callback = source(0x700, *route)
        assert "__cfi_slowpath(" in callback and "no recovered" not in callback, callback
        assert re.search(r"\(\*\)\(uint32_t,\s*uint64_t\)", callback), callback
        forward = source(0x768, *route)
        assert re.search(r"\bu?int32_t\s+(?:forward_version|sub_\w+)\(", forward), forward
        assert "psci_0_2_get_version()" in forward and "__builtin_trap" not in forward, forward
        hyp = source(0x790, *route)
        assert re.search(r"\bvoid cpu_hyp_reinit\((?:void)?\)", hyp), hyp
        assert "hvc #0x0" in hyp and "__builtin_trap" not in hyp, hyp
        assert hyp.count('"+r"') == 1 and hyp.count('"=r"') == 3, hyp
        void = source(0x7A8, *route)
        assert re.search(r"\bvoid (?:call_void|sub_\w+)\(", void), void
        assert "__builtin_trap" not in void, void

    # A name index can separate the markers from the token dictionary.
    # Exercise odd/even marker counts, a long name and a rebased pointer.
    def indexed_image(bad_sequence=False):
        return make_image(start, percpu=bool(base), recovery=True,
                          version="6.1.0", indexed_kallsyms=True, bad_sequence=bad_sequence,
                          extra_symbols=[(start + 0x554, "d" + "long_alias" * 16)])

    path.write_bytes(indexed_image())
    high = source(0x500)
    blob = base + start + 0x554
    assert f"g_{blob:X}_bytes[8]" in high and f"&g_{blob:X}_bytes[4]" in high, high
    assert "0xEF, 0xBE, 0xAD, 0xDE" in high and "0xDD, 0xCC" not in high, high
    for route in (["--llvm"], ["--llvm", "--llvm-opt=O0"]):
        text = source(0x500, *route)
        assert "original loaded image storage" in text, text
        assert f"0x{start + 0x558:X}ULL" in text, text

    # A duplicated sequence number cannot establish the table layout.
    path.write_bytes(indexed_image(bad_sequence=True))
    assert f"g_{blob:X}_bytes" not in source(0x500)

    # Short names fit both encodings. The zero-filled gap before the
    # name count looks like a legacy table in which every symbol aliases
    # _text. The offsets after the token index identify separate objects.
    data = make_image(start, contexts=True, modern_kallsyms=True,
                      extra_symbols=[(start + 0x200, "Tprobe"),
                                     (start + 0x210, "Dblob"), (start + 0x218, "Dnext")])
    if base:
        struct.pack_into("<Q", data, len(data) - 8, 0)  # zero link base is valid
    struct.pack_into("<II", data, start + 0x200, 0x100000A0, RET)  # adr x0, blob+4
    struct.pack_into("<III", data, start + 0x210, 0xDEADBEEF, 0x01020304, 0xAABBCCDD)
    path.write_bytes(data)
    blob = base + start + 0x210
    high = source(0x200)
    assert f"g_{blob:X}_bytes[8]" in high and f"&g_{blob:X}_bytes[4]" in high, high


def check_raw_kernel_platform(neverd, folder):
    path = folder / "platform.Image"
    common = [str(path), "--loader=binary", "--processor=aarch64"]
    start = 0x140

    def info(platform="auto", **options):
        data = make_image(start, **options)
        struct.pack_into("<Q", data, 16, 0x3000)
        # Repeated mrs x0, tpidrro_el0 also occurs in Linux kernel text.
        struct.pack_into("<8I", data, 0x100, *([0xD53BD060] * 8))
        path.write_bytes(data)
        return subprocess.check_output(
            [neverd, "info", *common, f"--platform={platform}"], text=True)

    detected = info()
    assert "Platform: sysv " in detected and "kallsyms" in detected, detected
    # Darwin symbol normalization would drop the first underscore.
    output = folder / "platform.c"
    for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
        subprocess.run([neverd, "decompile", *common, *route, f"--func={start:#x}",
                        "-o", str(output)], check=True)
        text = output.read_text()
        assert "__dma_clean_area(" in text and "__clean_dcache_area_poc(" in text, text
    assert "Platform: darwin" in info("darwin")
    assert "Platform: darwin" in info(magic=False)
    assert "Platform: darwin" in info(bad_index=True)


def check_patchable_entries(neverd, folder):
    # No call sites. A symbol and two ftrace NOPs precede each prologue.
    # In the first function the argument copy also precedes PACIASP.
    path = folder / "patchable.Image"
    at, base = 0x400, 0x530000
    labels = [(at, "tpatchable_add"), (at + 32, "Tpatchable_next")]
    data = bytearray(make_image(0x1000, extra_symbols=labels))
    struct.pack_into("<7I", data, at, NOP, NOP, 0xAA0003E2, PACIASP,
                     0x91001C40, AUTIASP, RET)  # mov x2,x0; add x0,x2,#7
    struct.pack_into("<6I", data, at + 32, NOP, NOP, PACIASP,
                     0xD2800240, AUTIASP, RET)
    path.write_bytes(data)
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    entry = base + at
    funcs = json.loads(subprocess.check_output([neverd, "funcs", "--json", *opts]))
    starts = {int(f["addr"], 16) for f in funcs}
    assert {x for x in starts if entry <= x < entry + 56} == {entry, entry + 32}
    for route in (["decompile"], ["decompile", "--llvm"],
                  ["decompile", "--llvm", "--llvm-opt=O0"], ["fast-decompile"]):
        source = subprocess.check_output([neverd, *route, *opts, f"--func={entry:#x}"],
                                         text=True)
        assert re.search(r"\breturn\b[^;]*\+ 7\b", source), (route, source)


def check_kernel_signature_entries(neverd, folder):
    # This leaf is not called and has no entry marker. A text label alone
    # does not make it a function, and the PAT must prove every byte and
    # every spelling before it can supplement discovery.
    image, pat = folder / "signatures.Image", folder / "kernel.pat"
    at, base = 0x400, 0x530000
    body = struct.pack("<4I", add_w0(6), add_w0(8), add_w0(11), RET)
    opts = [str(image), "--loader=binary", "--processor=aarch64",
            f"--load-base={base:#x}", "--json"]
    labels = [(at, "tmissing_leaf"), (at, "Wsecond_name"), (at, "ddata_alias"),
              (at + 24, "Tafter")]

    def write(symbols, **kwargs):
        data = bytearray(make_image(0x1000, extra_symbols=symbols, **kwargs))
        data[at:at + len(body)] = body
        image.write_bytes(data)

    def pattern(names, data=body):
        return (f"{data.hex().upper()} 00 0000 {len(data):04X}"
                + "".join(f" :0000 {name}" for name in names))

    def matches(*lines):
        pat.write_text("\n".join((*lines, "---", "")))
        return json.loads(subprocess.check_output([neverd, "sigs", *opts, "--sig-file", pat]))

    good = pattern(["missing_leaf", "second_name"])
    longer = pattern(["missing_leaf"], body + bytes(4))
    write(labels, symbol_prefixes=("tmissing_", "Wsecond_"))
    assert not matches(pattern(["other"])), "a different name is not a match"
    assert not matches(pattern(["missing_leaf", "data_alias"])), "data is not a text alias"
    assert not matches(pattern(["missing_leaf", "wrong"])), "unverified alias"
    assert not matches(pattern(["missing_leaf"], body[:12])), "short pattern"
    assert not matches(pattern(["missing_leaf"], body[:-4] + bytes(4))), "changed tail"
    prefix = good.replace("0010 :", "0014 :")
    assert not matches(prefix), "prefix only"
    # DEFC is the PAT checksum of the next four zero bytes.
    assert not matches(prefix.replace("00 0000 0014", "04 DEFC 0014")), "CRC window"
    assert not matches(prefix + " 00000001"), "mismatched literal tail"
    assert len(matches(prefix + " 00000000")) == 1, "literal tail"
    assert not matches(".." + longer[2:]), "wildcard despite enough fixed bytes"
    assert not matches(good.replace(":0000 second_name", ":0004 second_name")), "other offset"
    assert not matches(good + " ^0004 other"), "unresolved reference"
    assert not matches(good, longer) and not matches(longer, good), "conflicting lengths"
    assert not matches(good, pattern(["wrong"])), "competing spelling"
    rows = matches(good)
    assert len(rows) == 1, rows
    row = rows[0]
    assert int(row["addr"], 16) == base + at and row["func_len"] == len(body), row
    assert {row["name"], *row["aliases"]} == {"missing_leaf", "second_name"}, row
    assert not row["auto_name"] and row["name_evidence"] == "none", row
    assert not row["confirmed"] and not row["caller_confirmed"], row
    assert all(int(r["addr"], 16) != base + at for r in json.loads(
        subprocess.check_output([neverd, "funcs", *opts, "--sig-file", pat])))

    # A symbol at the start of a discovered function can veto conflicting
    # names. The byte-identical routine at the other offset must not survive.
    data = image.read_bytes()
    cursor = pattern(["return_cursor"], data[0x1040:0x1054])
    rows = matches(cursor)
    assert len(rows) == 1 and int(rows[0]["addr"], 16) == base + 0x1040, rows
    assert rows[0]["auto_name"] == "return_cursor", rows
    assert not matches(cursor + " :0000 wrong"), "a conflicting alias invalidates the claim"
    assert not matches(cursor.replace("return_cursor", "return_cursor.1")), "suffix mismatch"

    write(labels + [(at + 16, "Tlimit")])
    assert not matches(good, longer), "a crossing is not grounds to pick the shorter claim"
    write(labels + [(at + 8, "tinterior")])
    assert not matches(good), "a candidate crosses another entry"
    write(labels, bad_index=True)
    assert not matches(good), "malformed kallsyms must not supply entries"
    write([(at, "Dmissing_leaf"), (at + 16, "Tafter")])
    assert not matches(pattern(["missing_leaf"])), "a data label is not a function"
    long_name = "long_symbol" * 15
    write([(at, "t" + long_name), (at + len(body), "Tafter")], modern_kallsyms=True)
    rows = matches(pattern([long_name]))
    assert len(rows) == 1 and rows[0]["name"] == long_name and not rows[0]["auto_name"], rows


def check_kallsyms_layouts(neverd, folder):
    path, output = folder / "layout.Image", folder / "layout.c"
    opts = [str(path), "--loader=binary", "--processor=aarch64"]
    start = 0x1000
    # Several aligned offsets look like the start of the index. The
    # real one can end at EOF, but all 256 offsets must be present.
    data = make_image(start)
    struct.pack_into("<64I", data, 0x640, *([0x10000] * 64))
    for tail in (0, 1, 124, 127, 128):
        path.write_bytes(data + bytes(tail))
        assert "kallsyms" in subprocess.check_output([neverd, "info", *opts], text=True)
    for missing in (1, 4, 512):
        path.write_bytes(data[:-missing])
        assert "kallsyms" not in subprocess.check_output([neverd, "info", *opts], text=True)

    # A full group occupies exactly 768 sequence bytes. Padding the
    # preceding or following partial group must preserve its marker count.
    for count in (255, 256, 257, 511, 512, 513):
        data = make_image(start, indexed_kallsyms=True, total_symbols=count)
        path.write_bytes(data)
        assert "kallsyms" in subprocess.check_output([neverd, "info", *opts], text=True), count

    aliases = [(start, f"talias{i}") for i in range(270)]
    # _text and _stext are distinct. The latter can be the first symbol in
    # a text-only build. Equal addresses have different PC-relative words.
    for layout, text_only in (("absolute", False), ("absolute", True), ("wide-relative", True),
                              ("relative", True), ("pc-relative", False)):
        extra = aliases.copy()
        if layout == "pc-relative":
            extra.append((start, "t" + "long_symbol" * 16))
        data = make_image(start, layout=layout, text_only=text_only, extra_symbols=extra)
        path.write_bytes(data)
        info = subprocess.check_output([neverd, "info", *opts], text=True)
        assert "kallsyms" in info, (layout, info)
        for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
            base = 0x530000
            subprocess.run([neverd, "decompile", *opts, *route, f"--load-base={base:#x}",
                            f"--func={base + start:#x}", "-o", str(output)], check=True)
            text = output.read_text()
            assert "void __dma_clean_area(" in text and "__builtin_trap" not in text, text
            if not text_only:
                assert "__clean_dcache_area_poc(" in text, text
        if text_only and layout == "relative":
            # Without linker symbols, require independent agreement between
            # the Image extent and the last writable section of the EFI stub.
            stub = bytearray(data)
            stub.extend(bytes(0x4000 - len(stub)))
            pe, opt = 0x100, 0x118
            stub[:2] = b"MZ"
            struct.pack_into("<Q", stub, 16, 0x6000)
            struct.pack_into("<I", stub, 0x3C, pe)
            struct.pack_into("<4sHH12xHH", stub, pe, b"PE\0\0", 0xAA64, 1, 160, 0x206)
            struct.pack_into("<H", stub, opt, 0x20B)
            struct.pack_into("<8sIIII12xI", stub, opt + 160, b".data", 0x3000, 0x3000,
                             0x1000, 0x3000, 0xC0000040)
            for extent in (0x6000, 0x7000):
                struct.pack_into("<II", stub, opt + 56, extent, 0x1000)
                path.write_bytes(stub)
                mapped = json.loads(subprocess.check_output(
                    [neverd, "segments", *opts, "--json"], text=True))
                if extent == 0x6000:
                    assert len(mapped) == 2 and mapped[1]["name"] == ".bss", mapped
                    assert int(mapped[1]["size"], 16) == 0x2000, mapped
                else:
                    assert len(mapped) == 1, mapped
        if text_only and layout == "absolute":
            # Two plausible page-aligned origins must remain ambiguous.
            data[BANNER_OFFSET + start:BANNER_OFFSET + start + 32] = data[BANNER_OFFSET:BANNER_OFFSET + 32]
        elif text_only:
            struct.pack_into("<I", data, 4, branch(4, start + 0x1104))
        elif layout == "pc-relative":
            # A valid name permutation cannot redeem descending addresses.
            offsets = data.index(struct.pack("<256H", 0, *range(1, 511, 2))) + 512
            struct.pack_into("<i", data, offsets + 8, -offsets - 8)
            path.write_bytes(data)
            assert "kallsyms" not in subprocess.check_output([neverd, "info", *opts], text=True)
            data = make_image(start, layout=layout, extra_symbols=extra, bad_sequence=True)
        else:
            # Break address ordering in a legacy 64-bit table.
            at = data.index(struct.pack("<Q", 0xFFFF800012000000))
            struct.pack_into("<Q", data, at + 8, 0xFFFF800011FFFFFC)
        path.write_bytes(data)
        assert "kallsyms" not in subprocess.check_output([neverd, "info", *opts], text=True)


def check_legacy_bss(neverd, folder):
    start, base = 0x1000, 0x530000
    path = folder / "legacy.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    data = make_image(start, version="3.16.0", text_only=True, layout="absolute")
    link = 0xFFFF800012000000
    table, size = 0x270, 0x3000
    code = table + 7 * 8
    struct.pack_into("<QQQ", data, table, link + code, link + len(data), link + len(data) + size)
    # ADR x3, table+8; LDP the BSS limits, clear in eight-byte steps.
    struct.pack_into("<6I", data, code, 0x10FFFE83, 0xA8C11C66, 0xEB0700DF,
                     0x54000062, 0xF80084DF, branch(code + 20, code + 8))
    for corrupt in (None, table, table + 8, table + 16, code, code + 16):
        image = bytearray(data)
        if corrupt is not None:
            image[corrupt] ^= 1
        path.write_bytes(image)
        segments = json.loads(subprocess.check_output(
            [neverd, "segments", *opts, "--json"], text=True))
        if corrupt is None:
            assert len(segments) == 2 and segments[1]["name"] == ".bss", segments
            assert int(segments[1]["va"], 16) == base + len(data), segments
            assert int(segments[1]["size"], 16) == size, segments
        else:
            assert len(segments) == 1, segments


def kernel_sources(neverd, opts, entry, output):
    # Plain-C export cannot rely on the workbench's mapped-image fallback.
    for command in (["export", "--format=decompile"], ["decompile", "--llvm"],
                    ["decompile", "--llvm", "--llvm-opt=O0"]):
        subprocess.run([neverd, *command, *opts, f"--func={entry:#x}", "-o", str(output)],
                       check=True)
        yield output.read_text()


def check_flat_sections(neverd, folder):
    """Without EFI, require independent evidence for the ranges and file end."""
    path = folder / "flat.Image"
    # Make the read-only range larger than the C initializer limit.
    enable, init = 0x1F00, 0x104000
    mapper, helper = init + 0x100, init + 0x600
    init_data, writable, status, extent = init + 0x1000, init + 0x3000, init + 0x4808, init + 0x7000

    def adrp(pc, reg, target):
        delta = ((target >> 12) - (pc >> 12)) & 0x1FFFFF
        return 0x90000000 | ((delta & 3) << 29) | ((delta >> 2) << 5) | reg

    def image(*, mixed=False, stripped=False, end_init=writable, saved_reg=21):
        labels = [(0x1FC0, "Tlog_message"), (0x1FD8, "Tprintk"),
                  (enable, "T__enable_mmu"), (enable + 24, "Tafter_enable"),
                  (init, "T_sinittext"), (init + 0x800, "T_einittext")]
        if stripped:
            labels.extend([(mapper, "tmap_kernel"), (helper, "tmap_kernel_segment")])
        else:
            labels.extend([(init, "Tstext"), (0x2000, "R__start_rodata"),
                           (0x3000, "R__end_rodata"), (writable, "D__start_init_task"),
                           (writable, "dinit_thread_union"), (status, "D__early_cpu_boot_status")])
            if not mixed:
                labels.extend([(0x2000, "T_etext"), (init_data, "T__inittext_end"),
                               (init_data, "T__initdata_begin"), (end_init, "R__initdata_end"),
                               (writable, "R_sdata")])
        data = make_image(0x1000, extra_symbols=labels, text_only=stripped, boot_entry=init)
        data.extend(bytes(status + 8 - len(data)))
        struct.pack_into("<IIQQQ", data, 0, branch(0, init), 0, 0x80000, extent, 10)
        struct.pack_into("<6I", data, enable, 0xD2800002, adrp(enable + 4, 1, status),
                         0x91000021 | ((status & 0xFFF) << 10), 0xF9000022, 0xD5033FBF, 0xD5087621)
        if stripped:
            pc = mapper
            for begin, end in zip((0, 0x2000, init, init_data, writable),
                                  (0x2000, init, init_data, writable, extent)):
                struct.pack_into("<5I", data, pc, adrp(pc, 1, begin), adrp(pc + 4, 2, end),
                                 0x91000021, 0x91000042, branch(pc + 16, helper) | 0x80000000)
                pc += 20
            # The second range ends where the third starts. Its address
            # must live in a callee-saved register across the mapping call.
            struct.pack_into("<I", data, mapper + 24, adrp(mapper + 24, saved_reg, init))
            struct.pack_into("<I", data, mapper + 32, 0xAA0003E2 | (saved_reg << 16))
            struct.pack_into("<I", data, mapper + 40, 0xAA0003E1 | (saved_reg << 16))
        return data

    def regions(data, *args):
        path.write_bytes(data)
        result = subprocess.check_output([neverd, "segments", str(path), "--json", *args],
                                         text=True)
        return [(s["name"], int(s["va"], 16), int(s["size"], 16), s["flags"])
                for s in json.loads(result)]

    raw = ["--loader=binary", "--processor=aarch64"]
    data = image()
    expected = [(".text", 0, 0x2000, "R-X"), (".rodata", 0x2000, init - 0x2000, "R--"),
                (".init.text", init, init_data - init, "R-X"),
                (".init.data", init_data, writable - init_data, "RW-"),
                (".data", writable, len(data) - writable, "RW-")]
    assert regions(data, *raw) == expected
    rows = json.loads(subprocess.check_output([neverd, "identify", str(path), "--json"]))["rows"]
    assert len(rows) == 1 and rows[0]["loader"] == "binary"
    assert rows[0]["bits"] == 64 and rows[0]["processor"] == "aarch64"
    assert rows[0]["fingerprint"]["entry"] == rows[0]["fingerprint"]["base"] == "0x0"
    assert regions(data, "--loader=binary", "--processor=x86_64")[0][0] == "seg000"
    assert regions(data, "--loader=auto") == regions(data, "--loader=binary") == expected
    assert regions(data, *raw, "--load-base=0x680000", f"--load-entry={0x680000 + init:#x}") == [
        (name, at + 0x680000, size, flags) for name, at, size, flags in expected]
    assert regions(image(mixed=True), *raw) == [
        *expected[:2], (".init", init, writable - init, "RWX"), expected[-1]]
    # A small integer in read-only data is not proof of a second entry
    # midway through a function, even when it points to a plausible prologue.
    guesses = bytearray(data)
    struct.pack_into("<7I", guesses, 0x1FBC, NOP, PUSH_LR, NOP, PUSH_LR, RET, 0, PUSH_LR)
    struct.pack_into("<2Q", guesses, 0x2400, 0x1FC0, 0x1FC8)
    # A bare frame save after padding is weak evidence in both the loader
    # and the instruction scan. BTI, PAC and a direct call stand on their own.
    candidate = enable + 0x80
    struct.pack_into("<4I", guesses, candidate - 4, 0, PUSH_LR, POP_LR, RET)
    struct.pack_into("<4I", guesses, candidate + 12, 0, BTI, NOP, RET)
    struct.pack_into("<4I", guesses, candidate + 28, 0, PACIASP, AUTIASP, RET)
    for called in (False, True):
        if called:
            # Issue BL on a code page, not the page holding kallsyms.
            caller = init + 0x80
            call = branch(caller + 4, candidate) | 0x80000000
            struct.pack_into("<4I", guesses, caller, PUSH_LR, call, POP_LR, RET)
        path.write_bytes(guesses)
        entries = {int(f["addr"], 16) for f in json.loads(subprocess.check_output(
            [neverd, "funcs", str(path), *raw, "--json"]))}
        assert 0x1FC0 in entries and not entries.intersection({0x1FC8, 0x1FD4}), entries
        assert (candidate in entries) == called, entries
        assert {candidate + 16, candidate + 32} <= entries, entries

    stripped = image(stripped=True)
    assert regions(stripped, "--loader=auto") == expected
    assert regions(image(stripped=True, saved_reg=8), *raw)[0][0] == "seg000"
    struct.pack_into("<65s65s65s65s65s65s", stripped, 0x200, b"Linux", b"node",
                     b"5.10.0", b"(fixture)", b"aarch64", b"domain")
    message = b"\x014kernel message\n\0"
    stripped[0x3800:0x3800 + len(message)] = message
    struct.pack_into("<7I", stripped, 0x1FC0, PUSH_LR, adrp(0x1FC4, 0, 0x3800),
                     0x91200000, branch(0x1FCC, 0x1FD8) | 0x80000000, POP_LR, RET, RET)
    path.write_bytes(stripped)
    output = folder / "flat.c"
    for index, source in enumerate(kernel_sources(neverd, [str(path), *raw], 0x1FC0, output)):
        assert "__builtin_trap" not in source and "printk(" in source, source
        # LLVMC can refer to the original image object and its byte offset.
        assert r'"\0014kernel message\n"' in source or (index and "0x3800" in source), source
    # The read-only range has a short initializer and a long zero tail.
    # HighC can back the entire range and return a pointer into that array.
    struct.pack_into("<3I", stripped, 0x1FC0, adrp(0x1FC0, 0, 0x3900), 0x91240000, RET)
    for last in (0, 0xA5):
        # A nonzero final byte takes the initializer over the limit. The
        # address then has to refer to the original image.
        stripped[init - 1] = last
        path.write_bytes(stripped)
        for index, source in enumerate(kernel_sources(neverd, [str(path), *raw], 0x1FC0, output)):
            assert "__builtin_trap" not in source, source
            if index:
                assert "(unk_0) + 0x3900ULL" in source, source
            elif last:
                assert "(uintptr_t)0x3900ULL" in source and "return (uintptr_t)&unk_3900;" in source, source
            else:
                assert f"g_2000_bytes[{init - 0x2000}]" in source, source
                assert f"return (uintptr_t)&g_2000_bytes[{0x3900 - 0x2000}];" in source, source
    stripped[init - 1] = 0
    for at, word in ((mapper, RET), (mapper + 16, branch(mapper + 16, helper)),
                     (mapper + 36, branch(mapper + 36, helper + 4) | 0x80000000),
                     (mapper + 48, 0xD2800001), (mapper + 96, RET)):
        broken = bytearray(stripped)
        struct.pack_into("<I", broken, at, word)
        assert regions(broken, *raw)[0][0] == "seg000", at
    for broken in (image(end_init=writable + 8), data[:-1], data + b"x", stripped[:-8]):
        assert regions(broken, *raw)[0][0] == "seg000"
    for extra in (f"--load-size={status:#x}", f"--load-entry={writable:#x}", "--load-entry=0x2000"):
        assert regions(data, *raw, extra)[0][0] == "seg000"
    assert regions(data + b"x", *raw, f"--load-size={len(data):#x}")[0][0] == "seg000"
    for at in (0, 4, 8, 16, 24, 25, 32, 40, 48, 56, 60, enable + 8):
        broken = bytearray(data)
        broken[at] ^= 1
        assert regions(broken, *raw)[0][0] == "seg000", at


def check_efi_sections(neverd, folder):
    """A raw project still uses the flat Image's verified EFI protections."""
    path = folder / "efi.Image"
    base = 0x960000
    pe, opt = 0x100, 0x118
    text, writable = opt + 160, opt + 200

    def add_stub(image, split, extent, boot):
        struct.pack_into("<II8xQ32xII", image, 0, 0x91005A4D, branch(4, boot),
                         extent, 0x644D5241, pe)
        struct.pack_into("<4sHH12xHH", image, pe, b"PE\0\0", 0xAA64, 2, 160, 0x206)
        struct.pack_into("<H14xI12xII16xII4xH", image, opt, 0x20B, 0x1000, 0x1000,
                         0x200, extent, 0x1000, 10)
        size = split - 0x1000
        struct.pack_into("<8sIIII12xI", image, text, b".text", size, 0x1000, size,
                         0x1000, 0x60000020)
        struct.pack_into("<8sIIII12xI", image, writable, b".data", extent - split,
                         split, len(image) - split, split, 0xC0000040)

    data = bytearray(0x2800)
    add_stub(data, 0x2000, 0x4000, 0x1000)
    # Read a zero-filled word at RVA 0x3028.
    struct.pack_into("<III", data, 0x1000, 0xD0000008, 0xB9402900, RET)
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]

    def segments(image, *extra):
        path.write_bytes(image)
        result = subprocess.check_output([neverd, "segments", *opts, *extra, "--json"],
                                         text=True)
        return [(s["name"], int(s["va"], 16), int(s["size"], 16), s["flags"])
                for s in json.loads(result)]

    regions = [("<Image header>", base, 0x1000, "R-X"),
               (".text", base + 0x1000, 0x1000, "R-X"),
               (".data", base + 0x2000, 0x2000, "RW-")]
    assert segments(data) == regions
    output = folder / "efi.c"
    for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
        subprocess.run([neverd, "decompile", *opts, *route, f"--func={base + 0x1000:#x}",
                        "-o", str(output)], check=True)
        source = output.read_text()
        assert "__builtin_trap" not in source and "uint32_t" in source, source
    padded = data + bytes(0x1800) + b"tail"
    assert segments(padded, f"--load-entry={base + 0x1000:#x}") == [
        *regions, ("<Image tail>", base + 0x4000, 4, "R--")]
    # The signed file ends inside the virtual extent of .data. The table
    # is present on disk, but a memory read must see zero fill instead.
    signed = data + struct.pack("<IHH8s", 16, 0x200, 2, b"fixture")
    struct.pack_into("<I", signed, opt + 108, 6)
    struct.pack_into("<II", signed, opt + 144, len(data), 16)
    assert segments(signed) == regions
    dump = subprocess.check_output([neverd, "hex", *opts, "--json", "--size=16",
                                    f"--addr={base + len(data):#x}"], text=True)
    assert json.loads(dump)["bytes"] == "00" * 16, dump
    assert path.read_bytes() == signed
    assert segments(signed + b"x")[0][0] == "seg000"
    struct.pack_into("<II", signed, opt + 144, len(data) - 8, 24)
    assert segments(signed)[0][0] == "seg000"
    for image, extra in ((data[:-1], []), (data + b"cert", []),
                         (padded, ["--load-size=0x2800"]), (data, ["--load-offset=4"]),
                         (data, [f"--load-entry={base + 0x2000:#x}"])):
        assert segments(image, *extra)[0][0] == "seg000", extra
    for at in (0, 16, 56, pe + 4, opt + 56, opt + 68, text + 8, text + 20, text + 39,
               writable, writable + 12, writable + 20, writable + 39):
        broken = bytearray(data)
        broken[at] ^= 0x20
        assert segments(broken)[0][0] == "seg000", at

    # Earlier EFI Images have an empty relocation placeholder and one
    # combined RWX payload. Only the latter owns memory. Before image_size
    # was present the EFI extent exactly matched the physical file.
    old = bytearray(data)
    struct.pack_into("<8sIIII12xI", old, text, b".reloc", 0, 0, 0, 0, 0x42100040)
    struct.pack_into("<8sIIII12xI", old, writable, b".text", 0x3000, 0x1000,
                     0x1800, 0x1000, 0xE0500020)
    assert segments(old) == [regions[0], (".text", base + 0x1000, 0x3000, "RWX")]
    assert segments(old[:-1])[0][0] == "seg000"
    for at in (56, text + 8, text + 12, text + 16, text + 20, text + 39,
               writable + 8, writable + 20, writable + 39):
        broken = bytearray(old)
        broken[at] ^= 0x20
        assert segments(broken)[0][0] == "seg000", at
    broken = bytearray(old)
    struct.pack_into("<I", broken, 4, branch(4, len(old)))
    assert segments(broken)[0][0] == "seg000"
    struct.pack_into("<Q", old, 16, 0)
    assert segments(old)[0][0] == "seg000"
    struct.pack_into("<I", old, opt + 56, len(old))
    struct.pack_into("<I", old, writable + 8, len(old) - 0x1000)
    assert segments(old) == [regions[0], (".text", base + 0x1000, 0x1800, "RWX")]
    assert segments(old + b"x")[0][0] == "seg000"
    # An EFI entry or a boot branch inside virtual padding is not code.
    for at, value in ((4, branch(4, 0x2000)), (opt + 16, 0x2000)):
        broken = bytearray(data)
        struct.pack_into("<I", broken, at, value)
        assert segments(broken)[0][0] == "seg000"

    # EFI .text can include the kernel's linker-delimited read-only data.
    # The strings scan must stop at those bounds, even beside printable bytes.
    def strings(bounds, split=0x3000):
        image = make_image(0x1000, extra_symbols=bounds)
        image.extend(bytes(0x4000 - len(image)))
        add_stub(image, split, len(image), 0x1000)
        struct.pack_into("<16s16s16s", image, 0x27F0, b"before", b"inside", b"after")
        path.write_bytes(image)
        rows = json.loads(subprocess.check_output(
            [neverd, "strings", *opts, "--encodings=ascii", "--json"]))
        return [(int(row["addr"], 16) - base, row["value"]) for row in rows]

    bounds = [(0x2800, "R__start_rodata"), (0x2810, "R__end_rodata")]
    assert strings(bounds) == [(0x2800, "inside")]
    assert strings(bounds[:1]) == []
    # A pair spanning two mappings does not prove a file-backed range.
    assert strings([bounds[0], (0x3010, "R__end_rodata")]) == []
    # Moving the pool into ordinary .data must not list it twice.
    assert strings(bounds, 0x2000) == [
        (0x27F0, "before"), (0x2800, "inside"), (0x2810, "after")]

    # A per-CPU access escapes through a large EFI data section. Text-only
    # kallsyms has no object extent for the address used with TPIDR_EL1.
    entry = 0x1100
    large = make_image(0x1000, text_only=True, extra_symbols=[(entry, "Ttake_address")])
    large.extend(bytes(0x4000 - len(large)))
    add_stub(large, 0x3000, 0x203000, 0x2100)
    struct.pack_into("<6I", large, entry, 0xD0000000, 0x91002000, 0xD538D082,
                     0xB8626802, 0xB9000022, RET)
    path.write_bytes(large)
    for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
        subprocess.run([neverd, "decompile", *opts, *route, f"--func={base + entry:#x}",
                        "-o", str(output)], check=True)
        source = output.read_text()
        assert "tpidr_el1" in source and "__builtin_trap" not in source, source
        # The load and the returned address must use the same byte of
        # the zero-filled section, including when HighC embeds the entire range.
        if route:
            address = f"(unk_{base:X}) + 0x3008ULL"
        else:
            storage = f"g_{base + 0x3000:X}_bytes"
            assert f"{storage}[{0x203000 - 0x3000}]" in source, source
            address = f"&{storage}[8]"
        assert source.count(address) == 2, source
        assert any("return " in line and address in line for line in source.splitlines()), source

    # A raw early EFI mapping has the same unknown object extent after the
    # last text symbol as its native COFF counterpart.
    struct.pack_into("<8sIIII12xI", large, writable, b".reloc", 0, 0, 0, 0, 0x42100040)
    struct.pack_into("<8sIIII12xI", large, text, b".text", 0x202000, 0x1000,
                     len(large) - 0x1000, 0x1000, 0xE0500020)
    struct.pack_into("<3I", large, entry, 0xD0000000, 0x91002000, RET)
    path.write_bytes(large)
    for source in kernel_sources(neverd, opts, base + entry, output):
        assert "__builtin_trap" not in source and f"{base + 0x3008:X}" in source, source


def check_startup_bss(neverd, folder):
    path, output = folder / "startup.Image", folder / "startup.c"
    start, base = 0x220, 0x530000
    entry, boot, memset = 0x100, 0x140, 0x1C0
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    for layout, name in (("relative", "__primary_switched"), ("rela", "__mmap_switched")):
        symbols = [(entry, "Tload_counter"), (boot, "t" + name), (memset, "T__memset"),
                   (start, "Tstext"), (start + 4, "A_etext")]
        if layout == "relative":
            symbols.extend([(0x4000, "D_edata"), (0x4000, "D__bss_start"),
                            (0x5140, "B__bss_stop")])
        data = make_image(start, layout=layout, extra_symbols=symbols)
        rela = len(data) - 24
        data.extend(bytes(0x3E10 - len(data)))
        struct.pack_into("<I", data, 4, branch(4, start))
        struct.pack_into("<Q", data, 16, 0x6000)
        struct.pack_into("<I", data, memset, RET)
        # adr_l x0, start; mov x1, xzr; adr_l x2, stop; sub x2, x2, x0;
        # bl __memset; dsb ishst. The alignment gap is not file data or BSS.
        struct.pack_into("<8I", data, boot, 0x90000020, 0x91000000, 0xAA1F03E1,
                         0xB0000022, 0x91050042, 0xCB000042,
                         branch(boot + 24, memset) | 1 << 31, 0xD5033A9F)
        struct.pack_into("<III", data, entry, 0x90000028, 0xB9402900, RET)
        path.write_bytes(data)
        segments = [neverd, "segments", *opts, "--json"]
        mapped = json.loads(subprocess.check_output(segments, text=True))
        assert len(mapped) == 2 and mapped[1]["flags"] == "RW-", mapped
        assert int(mapped[1]["va"], 16) == base + 0x4000, mapped
        assert int(mapped[1]["size"], 16) == 0x1140, mapped
        for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
            subprocess.run([neverd, "decompile", *opts, *route, f"--func={base + entry:#x}",
                            "-o", str(output)], check=True)
            text = output.read_text()
            expected = f"unk_{base:X} + {0x4028}" if route else f"unk_{base + 0x4028:X}"
            assert expected in text and "__builtin_trap" not in text, text
        corrupt = [boot + 8, boot + 24, boot + 28, 17]
        if layout == "rela":
            corrupt.extend([4, rela, rela + 8, rela + 23])
        else:
            corrupt.append(boot + 17)  # Disagree with the named __bss_stop.
        for at in corrupt:
            damaged = bytearray(data)
            damaged[at] ^= 0x40
            path.write_bytes(damaged)
            assert len(json.loads(subprocess.check_output(segments, text=True))) == 1, at


def check_early_boot_tables(neverd, folder):
    path, output = folder / "tables.Image", folder / "tables.c"
    start, base = 0x220, 0x630000
    entry, create, enable = 0x100, 0x140, 0x180
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    symbols = [(entry, "Tcheck_page_table"), (create, "t__create_page_tables"),
               (enable, "T__enable_mmu"), (enable + 24, "Tafter_mmu")]
    for first, moved in ((25, False), (1, False), (1, True)):
        data = make_image(start, extra_symbols=symbols)
        struct.pack_into("<Q", data, 16, 0xC000)
        # adrp; add; cmp; cset w0,eq; ret. No file bytes at the comparison address.
        struct.pack_into("<5I", data, entry, 0x90000048, 0x91000108,
                         0xEB08001F, 0x1A9F17E0, RET)
        pair = create if first == 25 else enable
        struct.pack_into("<II", data, pair, 0x90000020 | first, 0x90000040 | (first + 1))
        write = enable if pair == create else enable + 8
        if moved:
            struct.pack_into("<II", data, write, 0xAA0103E3, 0xAA0203E4)
            first, write = 3, write + 8
        struct.pack_into("<II", data, write, 0xD5182000 | first, 0xD5182020 | (first + 1))
        path.write_bytes(data)
        for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
            subprocess.run([neverd, "decompile", *opts, *route, f"--func={base + entry:#x}",
                            "-o", str(output)], check=True)
            source = output.read_text()
            assert ("swapper_pg_dir" in source if not route else "unk_" in source), source
        data[write + 4] ^= 1  # TTBR1 no longer receives the second page.
        path.write_bytes(data)
        result = subprocess.run([neverd, "decompile", *opts, f"--func={base + entry:#x}",
                                 "--llvm", "-o", str(output)], capture_output=True, text=True)
        assert result.returncode and "incomplete relocatable" in result.stderr, result


def check_legacy_bug(neverd, folder):
    path, output = folder / "legacy-bug.Image", folder / "legacy-bug.c"
    start, base, link = 0x220, 0x620000, 0xFFFF800012000000
    entry, table = 0x100, 0x180
    data = make_image(start, version="3.18.0", layout="absolute", extra_symbols=[
        (entry, "Told_bug"), (entry + 8, "Tafter_bug"),
        (table, "R__start___bug_table"), (table + 24, "R__stop___bug_table")])
    struct.pack_into("<II", data, entry, NOP, 0xE7F001F2)
    struct.pack_into("<QQII", data, table, link + entry + 4, link + BANNER_OFFSET, 39, 0)
    path.write_bytes(data)
    cmd = [neverd, "decompile", str(path), "--loader=binary", "--processor=aarch64",
           f"--load-base={base:#x}", f"--func={base + entry:#x}", "-o", str(output)]
    views = ([], ["--llvm", "--llvm-opt=O0"])
    direct = (["--llvm"], ["--llvm", "--no-opt"])
    for route in (*views, *direct):
        subprocess.run([*cmd, *route], check=True)
        source = output.read_text()
        assert '__asm__ volatile(".inst 0xE7F001F2"' in source, source
        assert "__builtin_unreachable()" in source and "__builtin_trap" not in source, source
    for at in (entry + 4, table, table + 15, table + 20):
        bad = bytearray(data)
        bad[at] ^= 1
        path.write_bytes(bad)
        failure = f"decode failure at {base + entry + 4:#x}"
        # Inspection views may show independent instructions up to the gap.
        # A damaged instruction or table must never authorize a BUG trap.
        for route in views:
            output.unlink(missing_ok=True)
            subprocess.run([*cmd, *route], check=True)
            source = output.read_text()
            assert "Partial pseudocode" in source and "not for recompilation" in source, source
            assert failure in source and "effects unknown" in source, source
            assert ".inst" not in source and "__builtin_" not in source, source
        # Direct LLVM emission requires a complete function.
        for route in direct:
            output.unlink(missing_ok=True)
            result = subprocess.run([*cmd, *route], capture_output=True, text=True)
            assert result.returncode and failure in result.stderr, result
            assert not output.exists(), output


def check_text_only_contracts(neverd, folder):
    start, base = 0x1000, 0x580000
    path, output = folder / "text.Image", folder / "text.c"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    schedule, rcu, idle = start + 0xC0, start + 0xE0, start + 0x100
    fatal, warning = start + 0x140, start + 0x160
    symbols = [(schedule, "t__schedule"), (rcu, "Trcu_note_context_switch"),
               (idle, "tdo_idle.llvm.123"), (fatal, "Tbug_site"), (warning, "Twarn_site")]
    routes = ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"])

    def source(at, route):
        subprocess.run([neverd, "decompile", *opts, *route, f"--func={base + at:#x}",
                        "-o", str(output)], check=True, capture_output=True)
        return output.read_text()

    for version, parameter, rcu_arg in (
        ("3.18.0", "void", "int32_t cpu"), ("3.19.0", "void", "void"),
        ("4.3.0", "void", "void"), ("4.4.0", "uint8_t preempt", "void"),
        ("4.11.0", "uint8_t preempt", "void"),
        ("4.12.0", "uint8_t preempt", "uint8_t preempt"),
        ("5.14.0", "uint8_t preempt", "uint8_t preempt"),
        ("5.15.0", "uint32_t sched_mode", "uint8_t preempt"),
        ("6.11.0", "uint32_t sched_mode", "uint8_t preempt"),
        ("6.12.0", "int32_t sched_mode", "uint8_t preempt"),
    ):
        data = make_image(start, version=version, contexts=True, text_only=True,
                          extra_symbols=symbols)
        struct.pack_into("<65s65s65s65s65s65s", data, 0x200, b"Linux", b"node",
                         version.encode(), b"(fixture)", b"aarch64", b"domain")
        # Weak and final banners can have different build strings.
        struct.pack_into("<64s", data, BANNER_OFFSET, f"Linux version {version} (weak)\n".encode())
        struct.pack_into("<64s", data, 0x400, f"Linux version {version} (fixture)\n".encode())
        for at in (schedule, rcu, idle):
            struct.pack_into("<III", data, at, BTI, 0x52800020, RET)
        forward_flag = parameter == rcu_arg == "uint8_t preempt"
        if forward_flag:
            # and w0, w0, #1. C promotes this byte to int, but the call
            # must still pass the low bit to the RCU helper exactly once.
            struct.pack_into("<6I", data, schedule, BTI, PUSH_LR, 0x12000000,
                             branch(schedule + 12, rcu) | 1 << 31, POP_LR, RET)
        path.write_bytes(data)
        for route in routes:
            for at, decl in ((schedule, f"__schedule({parameter})"),
                             (rcu, f"rcu_note_context_switch({rcu_arg})"),
                             (idle, "do_idle_llvm_123(void)")):
                text = source(at, route)
                assert (f"void {decl} " in text or
                        f"void {decl.replace('(void)', '()')} " in text), (version, route, text)
                if at == schedule and forward_flag:
                    calls = re.findall(r"(?m)^ +rcu_note_context_switch\(([^;]+)\);", text)
                    assert len(calls) == 1 and "preempt" in calls[0], text
                    assert re.search(r"& (?:0x)?1\b", calls[0]), text
                    assert "bad source call" not in text, text

    for offset in (0x200 + 2 * 65, 0x400 + len("Linux version ")):
        bad = bytearray(data)
        bad[offset] ^= 1
        path.write_bytes(bad)
        assert "void __schedule(" not in source(schedule, [])

    # The only BRKs in the text-only fixture. Order differs from code order.
    struct.pack_into("<IIII", data, fatal, BTI, 0xD4210000, 0xD2800520, RET)
    struct.pack_into("<IIII", data, warning, BTI, 0xD4210000, 0xD2800560, RET)
    filename, table = start + 0x700, start + 0x800
    struct.pack_into("<32s", data, filename, b"kernel/test.c")
    for file_base in (0, 4):
        for field, site, flags in ((table, warning, 1), (table + 12, fatal, 0)):
            struct.pack_into("<iiHH", data, field, site + 4 - field,
                             filename - field - file_base, 12, flags)
        path.write_bytes(data)
        for route in routes:
            dead, live = source(fatal, route), source(warning, route)
            assert "brk #0x800" in dead and "__builtin_unreachable()" in dead, dead
            assert "brk #0x800" in live and "__builtin_unreachable()" not in live, live
            assert re.search(r"\breturn\s+(?:43|0x2B)\b", live, re.I), live
    for offset in (table, table + 4, table + 8, table + 12):
        bad = bytearray(data)
        struct.pack_into("<I", bad, offset, 0)
        path.write_bytes(bad)
        assert "__builtin_unreachable()" not in source(fatal, [])


def check_boot_page(neverd, folder):
    # The early boot header has no image_size and the referenced page is
    # outside the file. Preserve its page address, not a fabricated load.
    start, base = 0x200, 0x530000
    path, output = folder / "boot.Image", folder / "boot.c"
    data = make_image(start, contexts=True, layout="absolute", version="3.16.0")
    at = start + 0x4C0
    struct.pack_into("<4I", data, at, BTI, 0xF0000008, 0xF9400108, 0xD61F0100)
    path.write_bytes(data)
    for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
        subprocess.run([neverd, "decompile", str(path), "--loader=binary", "--processor=aarch64",
                        *route, f"--load-base={base:#x}", f"--func={base + at:#x}",
                        "-o", str(output)], check=True)
        text = output.read_text()
        assert f"adrp x8, __neverd_aarch64_page_{base + 0x3000:x}" in text, text
        assert "ldr x8, [x8]" in text and "br x8" in text, text


def check_boot_transfer(neverd, folder, *, elf):
    start, base = (0x200, 0xFFFFFF8100000000) if elf else (0x1000, 0x650000)
    path = folder / ("boot.vmlinux" if elf else "boot-transfer.Image")
    opts = [] if elf else ["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    switch, switched, callee, bugs = (start + i for i in (0x100, 0x140, 0x180, 0x1A0))
    # A real page argument is an external label in the physical body. It
    # must never be lowered as an incomplete scalar pointer in LLVMC.
    bodies = [
        (switch, "__primary_switch", (BTI, 0xF0000000,
                                       branch(switch + 8, callee) | 1 << 31, 0xD61F0100)),
        (switched, "__primary_switched", (BTI, 0xF9000015, 0xAA1403E0,
                                           branch(switched + 12, callee) | 1 << 31, 0xD4210000)),
        (callee, "boot_setup", (BTI, 0xF9400000, RET)),
    ]
    labels = [(name, 0x12, 1, at, len(body) * 4) for at, name, body in bodies]
    labels += [("__start___bug_table", 0x10, 1, bugs, 0),
               ("__stop___bug_table", 0x10, 1, bugs + 8, 0)]
    extra = [(at, "T" + name) for at, name, _ in bodies]
    extra += [(switched + 20, "Tafter_boot"), (bugs, "D__start___bug_table"),
              (bugs + 8, "D__stop___bug_table")]
    data = make_image(start, contexts=True, extra_symbols=extra, layout="pc-relative")
    for at, _, body in bodies:
        struct.pack_into(f"<{len(body)}I", data, at, *body)
    struct.pack_into("<II", data, switched + 20, 0xD2800520, RET)
    output = folder / "transfer.c"
    for warning in ((False, True) if elf else (False, True, None)):
        if warning is None:
            # Text-only kallsyms leaves the alternative storage after
            # start_kernel's BRK unnamed. Do not decode it as executable.
            data = make_image(start, contexts=True, text_only=True, extra_symbols=[
                (switch, "T__primary_switch"), (switched, "T__primary_switched"),
                (callee, "Tstart_kernel")])
            for at, _, body in bodies:
                struct.pack_into(f"<{len(body)}I", data, at, *body)
            struct.pack_into("<I", data, switched + 20, 0xFFFFFFFF)
        else:
            struct.pack_into("<iH", data, bugs, switched + 16 - bugs, warning)
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=labels)
                         if elf else data)
        for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
            def view(at):
                subprocess.run([neverd, "decompile", str(path), *opts, *route,
                                f"--func={base + at:#x}", "-o", str(output)], check=True)
                return output.read_text()

            text = view(switched)
            assert "brk #0x800" in text, text
            if warning:
                assert "naked" not in text, text
                continue
            assert "naked" in text and "str x21, [x0]" in text and "mov x0, x20" in text, text
            assert "__builtin_trap" not in text and "b __neverd_aarch64_code_" not in text, text
            text = view(switch)
            page = ((base + switch) & ~0xFFF) + 0x3000
            assert f"adrp x0, __neverd_aarch64_page_{page:x}" in text, text
            assert "br x8" in text and "__builtin_trap" not in text, text


def check_mops(neverd, folder, *, elf):
    path = folder / ("mops.vmlinux" if elf else "mops.Image")
    output = folder / "mops.c"
    start, base = 0x200, 0x780000
    options = [] if elf else ["--loader=binary", "--processor=aarch64",
                              f"--load-base={base:#x}"]
    fixtures = [
        ("clear_page", (0x19DF2420, 0x19DF6420, 0x19DFA420)),  # setpn, setmn, seten
        ("copy_page", (0x1D014440, 0x1D414440, 0x1D814440)),  # cpypwn, cpymwn, cpyewn
        ("__memset", (0x19C10443, 0x19C14443, 0x19C18443)),
        ("__memcpy", (0x1D010443, 0x1D410443, 0x1D810443)),
        ("__memmove", (0x19010443, 0x19410443, 0x19810443)),  # cpyfp, cpyfm, cpyfe
    ]
    for name, sequence in fixtures:
        at = start + 0x100
        # Page routines materialize their count. The pointer-returning
        # interfaces copy x0 to the updated destination, preserving x0.
        setup = {"clear_page": 0xD2820001, "copy_page": 0xD2820002}.get(name, 0xAA0003E3)
        body = (BTI, branch(at + 4, at + 28), setup, *sequence, RET, DSB, RET)
        size = len(body) * 4
        data = make_image(start, contexts=True, layout="pc-relative", version="7.0.0",
                          extra_symbols=[(at, "T" + name), (at + size, "Tafter_memory")])
        struct.pack_into(f"<{len(body)}I", data, at, *body)
        # The installed alternative removes the branch to the scalar arm.
        replacement = start + REPLACEMENT_OFFSET
        table = start + CONTEXT_TABLE_OFFSET
        struct.pack_into("<I", data, replacement, NOP)
        struct.pack_into("<iiHBB", data, table, at + 4 - table, replacement - table - 4,
                         37, 4, 4)
        if elf:
            labels = [(name, 0x12, 1, at, size)]
            if name.startswith("__"):
                labels.insert(0, (name[2:], 0x12, 1, at, size))
            data = linked_elf(data, start, base, contexts=True,
                              extra_symbols=labels)
        path.write_bytes(data)
        for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
            subprocess.run([neverd, "decompile", str(path), *options, *route,
                            f"--func={base + at:#x}", "-o", str(output)], check=True)
            text = output.read_text()
            assert "naked" in text and ".altinstructions" in text and "dsb sy" in text, text
            assert "__builtin_trap" not in text and "mrs %" not in text, text
            assert ".hword 37" in text and ".byte 4, 4" in text, text
            if re.search(r"(?m)^__attribute__.*\bsize_t ", text):
                assert "#include <stddef.h>" in text, text
            if name == "__memset":
                assert re.search(r"memset\w*\([^,]+, u?int32_t ", text), text
            lines = [line.strip() for line in text.splitlines()]
            first = next(i for i, line in enumerate(lines) if f".inst {sequence[0]:#010x}" in line)
            for i, word in enumerate(sequence):
                assert f".inst {word:#010x}" in lines[first + i], text


def check_raw_bss(neverd, folder, start, base):
    path = folder / "bss.Image"
    entry, file_end, begin, end = 0x100, 0x2000, 0x3000, 0x3120
    data = make_image(start, percpu=bool(base), extra_symbols=[
        (entry, "Tload_bss"), (file_end, "D_edata"),
        (begin, "B__bss_start" if base else "D__bss_start"),
        (begin + 40, "Bcounter"), (begin + 44, "Bnext"), (end, "B__bss_stop")])
    data.extend(bytes(file_end - len(data)))
    struct.pack_into("<Q", data, 16, 0x4000)
    # adrp x8, .bss; ldr w0, [x8, #40]; ret
    struct.pack_into("<III", data, entry, 0xF0000008, 0xB9402900, RET)
    common = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]

    def segments(blob, *options):
        path.write_bytes(blob)
        return json.loads(subprocess.check_output(
            [neverd, "segments", *common, "--json", *options], text=True))

    mapped = segments(data)
    assert len(mapped) == 2 and int(mapped[0]["size"], 16) == file_end, mapped
    assert mapped[1]["name"] == ".bss" and mapped[1]["flags"] == "RW-", mapped
    assert int(mapped[1]["va"], 16) == base + begin, mapped
    assert int(mapped[1]["size"], 16) == end - begin, mapped
    for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
        output = folder / "bss.c"
        proc = subprocess.run([neverd, "decompile", *common, *route, f"--func={base + entry:#x}",
                               "-o", str(output)], text=True, capture_output=True)
        assert proc.returncode == 0, proc.stderr
        text = output.read_text()
        if route:
            assert "original loaded image storage" in text, text
            assert f"unk_{base:X} + {begin + 40}" in text, text
        else:
            assert f"neverd.image: 0x{base + begin + 40:X}" in text, text
            assert re.search(rf"\breturn [^;]*\bunk_{base + begin + 40:X}\b", text), text

    # A selected file slice or stale linker/boot bounds cannot grow the mapping.
    assert len(segments(data + b"x", f"--load-size={file_end:#x}")) == 1
    assert len(segments(data[:-1])) == 1
    # An EFI certificate directory accounts for a file-only suffix. An
    # unclaimed byte, an incorrect directory size or overlap is not a match.
    signed = data + struct.pack("<IHH8s", 16, 0x200, 2, b"fixture")
    pe = 0x40
    signed[:2] = b"MZ"
    struct.pack_into("<I", signed, 0x3C, pe)
    struct.pack_into("<4sHH12xHH", signed, pe, b"PE\0\0", 0xAA64, 1, 160, 0x206)
    optional = pe + 24
    struct.pack_into("<H", signed, optional, 0x20B)
    struct.pack_into("<I", signed, optional + 108, 6)
    cert = optional + 112 + 4 * 8
    struct.pack_into("<II", signed, cert, file_end, 16)
    assert len(segments(signed)) == 2
    assert len(segments(signed + b"x")) == 1
    struct.pack_into("<II", signed, cert, file_end, 8)
    assert len(segments(signed)) == 1
    signed.extend(bytes(begin - file_end))
    struct.pack_into("<II", signed, cert, file_end, len(signed) - file_end)
    assert len(segments(signed)) == 1
    struct.pack_into("<Q", data, 16, begin)
    assert len(segments(data)) == 1


def check_smccc(neverd, folder, start, base, *, idle_result, elf=False, rela=False):
    path = folder / ("smccc.vmlinux" if elf else "smccc.Image")
    features, private, unknown = (start + n for n in (0xC0, 0xF0, 0x110))
    idle, idle_caller, flush, unlisted = (start + n for n in (0x128, 0x150, 0x178, 0x188))
    table, relocations = start + 0x1E0, start + 0x210
    idle_name = "cpu_idle_poll" if elf else "cpu_idle_poll.isra.0"
    hinted, hint = start + 0x1A0, start + 0x1C8
    guarded = start + 0x2D8
    offline, offline_caller = start + 0x308, start + 0x260
    idle_trace, enable_irqs = start + 0x274, start + 0x1D4
    other_trace, tick_exit = start + 0x310, start + 0x208
    symbols = [
        (features, "Tfeatures", 40),
        (private, "Tprivate_hvc", 20),
        (unknown, "Tunknown_hvc", 20),
        (idle, "t" + idle_name, 32 if idle_result or elf else 40),
        (idle_caller, "Tidle_caller", 32),
        (flush, "t__kvm_nvhe_handle___kvm_flush_vm_context", 4),
        (unlisted, "t__kvm_nvhe_handle___unlisted", 4),
        (hinted, "Thinted_service", 40),
        (hint, "T__arm_smccc_sve_check", 12),
        (guarded, "Tshrink_wrapped_save", 40),
        (offline, "Tarch_cpu_idle_dead", 8),
        (offline_caller, "Tcall_cpu_idle_dead", 20),
        (idle_trace, "ttrace_cpu_idle", 12),
        (enable_irqs, "tarch_local_irq_enable", 12),
        (other_trace, "tother_trace", 12),
        (tick_exit, "ttick_nohz_idle_exit", 8),
        (table, "d__kvm_nvhe_host_hcall", 24),
        (table + 24, "d" + "padding" * 22, 8),  # Two-byte compressed length.
    ]
    if rela:
        symbols.extend(((relocations, "r__pi_rela_start", 72),
                        (relocations + 72, "r__pi_rela_end", 0)))
    data = make_image(start, contexts=True, version="6.12.0", modern_kallsyms=True,
                      extra_symbols=[(address, typed) for address, typed, _ in symbols],
                      symbol_prefixes=("ttrace_cpu", "tarch_local_irq", "ttick_nohz_idle"))

    def words(offset, *instructions):
        struct.pack_into("<" + "I" * len(instructions), data, offset, *instructions)

    # The selector and feature are set before choosing the conduit. The
    # common exit stores the output-only x3 through the output-only x2.
    words(features, BTI, 0x52800020, 0x72B00000, 0x528000E1,
          (cbz_w1(features + 16, features + 28) & ~31) | 2,
          0xD4000003, branch(features + 24, features + 32), 0xD4000002,
          0xF9000043, RET)
    # The old slot 1 took x1. This kernel's slot 1 returns with only x0
    # supplied. Slot 2 points outside the catalog and keeps the raw shape.
    words(private, BTI, 0x52800020, 0x72B8C000, 0xD4000002, RET)
    words(unknown, BTI, 0x52800040, 0x72B8C000, 0xD4000002, RET)
    # One build returns an explicit w0 after the trace. In the other, both
    # paths leave scratch x0, but only one calls an untyped trace helper.
    words(idle_trace, BTI, 0x910003E0, RET)  # mov x0, sp
    words(enable_irqs, BTI, 0xD50343FF, RET)  # msr daifclr, #3
    words(other_trace, BTI, 0x910003E0, RET)
    words(tick_exit, BTI, RET)
    if idle_result:
        poll_end = (0x52800020,)
    elif elf:
        # A straight-line epilogue cannot reuse the trace's argument as a result.
        poll_end = (branch(idle + 20, enable_irqs) | 1 << 31,)
    else:
        poll_end = (cbz_w1(idle + 20, idle + 28),
                    branch(idle + 24, other_trace) | 1 << 31,
                    branch(idle + 28, enable_irqs) | 1 << 31)
    words(idle, BTI, PUSH_LR, 0x12800000, 0xD5384101,  # mrs x1, sp_el0
          branch(idle + 16, idle_trace) | 1 << 31, *poll_end, POP_LR, RET)
    words(idle_caller, BTI, PUSH_LR, 0x52800920,
          branch(idle_caller + 12, idle) | 1 << 31,
          branch(idle_caller + 16, tick_exit) | 1 << 31,
          add_w0(2) if idle_result else 0x528002E0, POP_LR, RET)
    words(flush, RET)
    words(unlisted, RET)
    # Both routes reach SMC with the same service ID. The detour can attach
    # the SVE hint to the selector without changing its arguments.
    words(hinted, BTI, PUSH_LR, 0x52800020, 0x72B00000, 0x528000E1,
          (cbz_w1(hinted + 20, hinted + 28) & ~31) | 2,
          branch(hinted + 24, hint) | 1 << 31, 0xD4000003, POP_LR, RET)
    words(hint, BTI, 0xB2700000, RET)
    # One returning arm saves and restores x23/x24. The failing arm
    # spills them again immediately before the terminal stack-check call.
    words(guarded, BTI, 0xA9BE7BFD,
          cbz_w1(guarded + 8, guarded + 20) & ~31, 0xA90163F7, 0xA94163F7,
          cbz_w1(guarded + 20, guarded + 32), 0xA8C27BFD, RET,
          0xA90163F7, branch(guarded + 36, start + 0x540) | 1 << 31)
    words(offline, BTI, 0xD61F0200)  # br x16 into the platform shutdown path
    words(offline_caller, BTI, PUSH_LR,
          branch(offline_caller + 8, offline) | 1 << 31, 0x52800560, RET)
    linked = base if elf else 0xFFFF800012000000
    if rela:
        relative_base = len(data) - 8
        struct.pack_into("<Q", data, relative_base, 0)
        for i, (field, addend) in enumerate(((relative_base, 0),
                                              (table + 8, flush),
                                              (table + 16, unlisted))):
            struct.pack_into("<QQQ", data, relocations + i * 24,
                             linked + field, 1027, linked + addend)
    else:
        struct.pack_into("<QQQ", data, table, 0, linked + flush, linked + unlisted)
    if elf:
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=[
            (typed[1:], 0x12 if typed[0] in "tT" else 0x11, 1, offset, size)
            for offset, typed, size in symbols]))
    else:
        path.write_bytes(data)
    options = [] if elf else ["--loader=binary", "--processor=aarch64",
                              f"--load-base={base:#x}"]

    for route in ([], ["--llvm"]):
        def source(offset):
            output = folder / "smccc.c"
            proc = subprocess.run([neverd, "decompile", str(path), *options, *route,
                                   f"--func={base + offset:#x}", "-o", str(output)],
                                  capture_output=True, text=True)
            assert proc.returncode == 0, proc.stderr
            return output.read_text()

        public = source(features)
        assert "smc #0x0" in public and "hvc #0x0" in public, public
        assert public.count('"+r"') == 4 and public.count('"=r"') == 4, public
        assert re.search(r"=\s*(?:_nd_)?smccc_x3\w*;", public), public
        known = source(private)
        assert known.count('"+r"') == 1 and known.count('"=r"') == 3, known
        assert "__builtin_trap" not in public + known, public + known
        with_hint = source(hinted)
        assert "__arm_smccc_sve_check(" in with_hint, with_hint
        assert with_hint.count('"+r"') == 2 and with_hint.count('"=r"') == 2, with_hint
        raw = source(unknown)
        assert raw.count('"+r"') == 4 and ' __asm__("x7")' in raw, raw
        poll_name = r"cpu_idle_poll(?:[._]isra[._]0)?"
        signature = poll_name + r"\((?:void)?\)"
        # A surviving word result has the declared C int width. X0 is
        # the carrier, not an unsigned 64-bit source return type.
        result_type = "int32_t" if idle_result else "void"
        caller = source(idle_caller)
        assert re.search(r"\b" + result_type + r"\s+" + signature, caller), caller
        assert "tick_nohz_idle_exit();" in caller, caller
        call = poll_name + r"\(\)"
        assert "__builtin_trap" not in caller, caller
        if idle_result:
            assert re.search(r"(?:=|\breturn)\s+[^;\n]*" + call, caller), caller
        else:
            assert re.search(r"(?m)^\s+" + call + r";", caller), caller
        poll = source(idle)
        assert re.search(r"\b" + result_type + r"\s+" + signature, poll), poll
        if idle_result:
            assert re.search(r"\breturn\s+(?:0x)?1[UuLl]*\s*;", poll), poll
        saved = source(guarded)
        assert "__stack_chk_fail();" in saved, saved
        assert "__builtin_trap" not in saved, saved
        dead = source(offline_caller)
        assert "arch_cpu_idle_dead();" in dead, dead
        assert "_Noreturn" in dead or "__builtin_unreachable()" in dead, dead
        assert not re.search(r"\breturn\s+(?:43|0x2b)\b", dead, re.I), dead


def check_guest_exit(neverd, folder):
    # Keep the VHE entry points off 16-byte boundaries, and distinct from
    # the local labels at the fault sites in the guest-exit continuation.
    start, base = 0x220, 0x530000
    enter, leave, table = start + 0x34, start + 0x48, start + 0x1B0
    first, last, fixup = leave + 20, leave + 24, leave + 32
    save = leave + 60
    restore = save + 88
    end = restore + 100
    path, output = folder / "guest.Image", folder / "guest.c"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]

    def fixture(case):
        symbols = [(enter, "T__guest_enter"), (leave, "T__guest_exit"),
                   (first, "tabort_guest_exit_start"), (last, "tabort_guest_exit_end"),
                   (save, "T__fpsimd_save_state"), (restore, "T__fpsimd_restore_state"),
                   (end, "Tafter_restore")]
        if case == "global":
            symbols[2] = (first, "Tabort_guest_exit_start")
        if case == "other-context":
            symbols[3] = (last, "t__kvm_nvhe_abort_guest_exit_end")
        if case != "absent":
            size = 24 if case == "duplicate" else 16
            symbols.extend(((table, "T__start___kvm_ex_table"),
                            (table + size, "T__stop___kvm_ex_table")))
        data = make_image(start, contexts=True, version="5.10.209-android12-9",
                          extra_symbols=symbols)
        struct.pack_into("<5I", data, enter, BTI, NOP, NOP, NOP, RET)
        # Save ELR/ESR/SPSR_EL2, unmask SError, and restore the interrupted
        # state only on the exceptional return path.
        struct.pack_into("<15I", data, leave, 0xD53C4022, 0xD53C5203, 0xD53C4004,
                         0xAA0003E5, 0xD50344FF, ISB, 0xD50344DF, RET, 0xD50344DF,
                         0xD2B00000, 0xD51C4022, 0xD51C5203, 0xD51C4004, 0xAA050000, RET)
        # STP/LDP q0..q31 in pairs; the last pair writes back x0.
        for at, opcode in ((save, 0xAD000000), (restore, 0xAD400000)):
            struct.pack_into("<I", data, at, BTI)
            for pair in range(16):
                word = opcode | pair << 16 | (2 * pair + 1) << 10 | 2 * pair
                if pair == 15:
                    word |= 1 << 23
                struct.pack_into("<I", data, at + 4 + 4 * pair, word)
        struct.pack_into("<5I", data, save + 68, 0xD53B4421, 0xB9002001,
                         0xD53B4401, 0xB9002401, RET)
        struct.pack_into("<8I", data, restore + 68, 0xB9402001, 0xD51B4421,
                         0xB9402401, 0xD53B4400, 0xEB01001F, 0x54000040, 0xD51B4401, RET)
        struct.pack_into("<I", data, end, RET)
        # Each field is relative to its own word, not the record base.
        if case == "branch":
            struct.pack_into("<I", data, fixup + 4, 0xB4000040)  # cbz x0, .+8
        sites = (first, last, first) if case == "duplicate" else (first, last)
        for index, site in enumerate(sites):
            record = table + 8 * index
            target = fixup + (4 if case == "mismatch" and index else 0)
            struct.pack_into("<ii", data, record, site - record, target - (record + 4))
        path.write_bytes(data)
        listing = subprocess.check_output([neverd, "funcs", *opts, "--json"], text=True)
        return {int(row["addr"], 16) - base: row for row in json.loads(listing)}

    # A pair of names alone, or two records that disagree on their target,
    # must not extend the exit past its ordinary return into the fixup.
    for case in ("absent", "mismatch", "global", "other-context", "duplicate", "branch"):
        entries = fixture(case)
        assert entries[leave]["size"] <= fixup - leave, (case, entries[leave])
        for text in kernel_sources(neverd, opts, base + leave, output):
            assert "__kvm_ex_table" not in text and "msr elr_el2" not in text.lower(), text

    entries = fixture("valid")
    assert entries[enter]["name"] == "__guest_enter", entries[enter]
    for site in (first, last):
        assert site not in entries, entries[site]
    for at, name, limit in ((leave, "__guest_exit", save), (save, "__fpsimd_save_state", restore),
                            (restore, "__fpsimd_restore_state", end)):
        row = entries[at]
        assert row["name"] == name and row["size"] == limit - at, row
        for source in kernel_sources(neverd, opts, base + at, output):
            text = source.lower()
            assert "__builtin_trap" not in text and "__neverd_aarch64_code_" not in text, source
            if at != leave:
                assert re.search(rf"\bvoid\s+{name}\(", text), source
                op = "stp" if at == save else "ldp"
                for q in range(0, 32, 2):
                    assert f"{op} q{q}, q{q + 1}," in text, source
                assert "fpsr" in text and "fpcr" in text, source
                continue
            assert "__kvm_ex_table" in text and "msr daifclr, #4" in text, source
            fields = re.findall(r"\.long (\.l\w+)\+(\d+) - \.", text)
            assert len({label for label, _ in fields}) == 1, source
            assert [int(offset) for _, offset in fields] == [
                pc - leave for pc in (first, fixup, last, fixup)
            ], source
            assert text.count("msr daifset, #4") == 2 and "isb" in text, source
            for index, reg in enumerate(("elr_el2", "esr_el2", "spsr_el2"), 2):
                assert f"mrs x{index}, {reg}" in text and f"msr {reg}, x{index}" in text, source
            assert "orr x0, x0, x5" in text and len(re.findall(r"\bret\b", text)) == 2, source


def check_cold_fragment(neverd, folder, start, base):
    # A separate FDE makes the cold label look like a tail call. Only a
    # matching non-function label that rejoins the owner continues its CFG.
    path, output = folder / "split.vmlinux", folder / "split.c"
    owner, cold = start + 0x240, start + 0xC0
    data = make_image(start, contexts=True, version="6.18.0")
    struct.pack_into("<5I", data, owner, BTI, cbz_w1(owner + 4, owner + 16),
                     add_w0(5), RET, branch(owner + 16, cold))
    rejoin = branch(cold + 4, owner + 8)
    for name, kind, final, continuation in (
        ("split.cold", 0, rejoin, True),
        ("other.cold", 0, rejoin, False),
        ("split.cold", 2, rejoin, False),  # STT_FUNC
        ("split.cold", 0, RET, False),
        ("split.cold", 0, branch(cold + 4, owner), False),
    ):
        struct.pack_into("<II", data, cold, add_w0(37), final)
        symbols = [("split", 0x12, 1, owner, 20), (name, kind, 1, cold, 8)]
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=symbols,
                                    frame_range=(cold, 8)))
        for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
            proc = subprocess.run([neverd, "decompile", str(path), "--no-debug", *route,
                                   f"--func={base + owner:#x}", "-o", str(output)],
                                  text=True, capture_output=True)
            assert proc.returncode == 0, proc.stderr
            text = output.read_text()
            if continuation:
                assert ".cold" not in text and "__builtin_trap" not in text, text
                assert re.search(r"\+ (?:0x25|37)\b", text), text
                proc = subprocess.run([neverd, "decompile", str(path), "--no-debug", *route,
                                       f"--func={base + cold:#x}", "-o", str(output)],
                                      text=True, capture_output=True)
                assert proc.returncode == 0, proc.stderr
                part = output.read_text()
                assert "naked" in part and "void split_cold(" in part, part
                assert f"b __neverd_aarch64_code_{base + owner + 8:x}" in part, part
            else:
                assert name in text and name.replace(".", "_") + "(" in text, text


def check_stripped_nvhe(neverd, folder, start):
    # Older Images retain the section bounds and omit the nVHE function
    # symbols. The next signed frame is the direct target of the earlier BL.
    setup, transfer, owner, other = (start + n for n in (0xC0, 0x120, 0x138, 0x180))
    path, output = folder / "nvhe.Image", folder / "nvhe.c"
    symbols = [(setup, "Tsetup"), (transfer, "T__hyp_text_start"),
               (other + 8, "T__hyp_text_end"), (start + 0x200, "D__hyp_rodata_start"),
               (start + 0x220, "D__hyp_rodata_end")]

    def source(entry):
        result = subprocess.run([neverd, "decompile", str(path), "--loader=binary",
                                 "--processor=aarch64", *route, f"--func={entry:#x}",
                                 "-o", str(output)], capture_output=True, text=True)
        assert not result.returncode, result.stderr
        return output.read_text()

    for version, target in (("5.10.0-android13-1", owner), ("5.15.0-android13-2", owner),
                            ("5.15.0-android14-3", other)):
        data = make_image(start, contexts=True, extra_symbols=symbols, version=version)
        struct.pack_into("<Q", data, 16, 0x4000)
        # Selector 2 is __pkvm_init in this setup ABI. Supply exactly x1..x5.
        struct.pack_into("<10I", data, setup, BTI, 0x52800040, 0x72B8C000,
                         0xD2800021, 0xD2800042, 0xD2800063, 0xD2800084, 0xD28000A5,
                         0xD4000002, RET)
        struct.pack_into("<6I", data, transfer, BTI, PUSH_LR,
                         branch(transfer + 8, target) | 1 << 31,
                         0xAA0003EA, 0xD2800080, 0xD63F0140)  # mov x10,x0; mov x0,#4; blr x10
        struct.pack_into("<6I", data, owner, PACIASP, PUSH_LR, 0xD2800540, POP_LR, AUTIASP, RET)
        struct.pack_into("<2I", data, other, BTI, RET)
        path.write_bytes(data)
        for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
            service = source(setup)
            assert ' __asm__("x5")' in service, service
            assert (' __asm__("x6")' in service) == (target == other), service
            view = source(transfer)
            assert "__neverd_aarch64_raw_call(" in view, view
            assert bool(re.search(r"\breturn\b", view)) == (target == other), view


def check_register_state(neverd, folder, start, base, *, elf=False):
    # Physical order differs from dominance order. The first definition
    # of w10 is a subregister view in the last block.
    select, caller, slow, copy, move, checked, panic, part, hot = (
        start + i for i in (0xC0, 0xF0, 0x120, 0x180, 0x1B0, 0x1C0, 0x1F0, 0x210, 0x240))
    reordered = (BTI, branch(select + 4, select + 20),
                 0xF100003F, 0x1A8A03E0, RET,  # cmp x1, #0; csel w0, wzr, w10, eq
                 0xF940000A, 0xD34D354A, branch(select + 28, select + 8))
    across = (BTI, PUSH_LR, 0xAA0003E9, branch(caller + 12, slow) | 1 << 31,
              0xF9000129, POP_LR, RET)  # mov x9,x0; bl slow; str x9,[x9]
    # preserve_most saves x9..x15. The negative case omits one restore.
    frame = (PACIASP, 0xF81B0FEF, 0xA90137EE, 0xA9022FEC, 0xA90327EA,
             0xA9047BFD, 0xD2800029, 0x52800020, 0xA9447BFD,
             0xA94327EA, 0xA9422FEC, 0xA94137EE, 0xF84507EF, AUTIASP, RET)
    # A preceding call clobbers the argument bank. All three memcpy
    # arguments are established afterwards even if the routine is a stub.
    copied = (BTI, PUSH_LR, branch(copy + 8, slow) | 1 << 31,
              0xD2800800, 0xD2801001, 0x52801002, branch(copy + 24, move) | 1 << 31,
              POP_LR, RET)
    fatal = (BTI, PUSH_LR, 0x52800040, 0xD2800081, 0xD2800102,
             branch(checked + 20, panic) | 1 << 31)
    tables, alloc, remove, huge = (start + i for i in (0x260, 0x2A8, 0x2B0, 0x2B8))
    # The three calls take one, two and five arguments respectively.
    table_calls = (BTI, PUSH_LR, 0x52800040, branch(tables + 12, alloc) | 1 << 31,
                   0xAA0003E1, 0xD2800200, branch(tables + 24, remove) | 1 << 31,
                   0xD2800200, 0xD2800041, 0xD2800062, 0xD2800083, 0xD28000A4,
                   branch(tables + 48, huge) | 1 << 31, 0x12000000, POP_LR, RET)
    bodies = [(select, "reordered", reordered), (caller, "across", across),
              (tables, "table_calls", table_calls), (alloc, "get_safe_page", (BTI, RET)),
              (remove, "tlb_remove_table", (BTI, RET)), (huge, "move_huge_pmd", (BTI, RET)),
              (slow, "__list_del_entry_valid_or_report", frame),
              (copy, "copy_call", copied), (move, "__memcpy", (BTI, RET)),
              (checked, "size_failure", fatal), (panic, "__fortify_panic", (BTI, 0xD61F0200)),
              (hot, "split", (BTI, 0xAA0003F6, branch(hot + 8, part), 0xF9000028, RET))]
    symbols = [(at, "T" + name) for at, name, _ in bodies]
    symbols += [(slow + 4 * len(frame), "tafter_slow"),
                (part, "tsplit.cold"), (part + 8, "tneighbor")]
    data = make_image(start, contexts=True, version="6.18.0-android17-5-fixture",
                      modern_kallsyms=True, extra_symbols=symbols)
    for at, _, ops in bodies:
        struct.pack_into(f"<{len(ops)}I", data, at, *ops)
    struct.pack_into("<I", data, checked + 4 * len(fatal), 0xFFFFFFFF)
    struct.pack_into("<II", data, part, 0xF94002C8, branch(part + 4, hot + 12))
    path = folder / ("state.vmlinux" if elf else "state.Image")
    output = folder / "state.c"
    options = [] if elf else ["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]

    def write():
        entries = [(name, 0x12, 1, at, 4 * len(ops)) for at, name, ops in bodies]
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=entries)
                         if elf else data)

    def decompile(entry):
        proc = subprocess.run([neverd, "decompile", str(path), *options, *route, "--no-debug",
                               f"--func={base + entry:#x}", "-o", str(output)],
                              text=True, capture_output=True)
        assert not proc.returncode, proc.stderr
        return output.read_text()

    for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
        write()
        view = decompile(select)
        assert "__builtin_trap" not in view and re.search(r">> (?:13|0xD)\b", view), view
        view = decompile(caller)
        assert "__list_del_entry_valid_or_report(" in view and "__builtin_trap" not in view, view
        for entry, target, name in ((copy, move, "__memcpy"), (checked, panic, "__fortify_panic")):
            view = decompile(entry)
            assert "__builtin_trap" not in view, view
            # A flat Image can give a helper an address-qualified C name.
            # It must still link to the original symbol and take three arguments.
            alias = f"{name}_{base + target:X}"
            if re.search(rf'\b{alias}\([^;\n]*\) __asm__\("{name}"\);', view):
                name = alias
            assert re.search(rf"(?m)^ +[^\n;]*\b{name}\([^\n;,]+,[^\n;,]+,[^\n;,]+\);", view), view
        view = decompile(tables)
        assert "__builtin_trap" not in view, view
        for helper, arity in (("get_safe_page", 1), ("tlb_remove_table", 2), ("move_huge_pmd", 5)):
            actual = re.search(rf"(?m)^ +[^;\n]*\b{helper}\(([^;\n]*)\)", view)
            assert actual and actual[1].count(",") == arity - 1, view
        if not elf:
            view = decompile(part)
            assert "naked" in view and "ldr x8, [x22]" in view and "__builtin_trap" not in view, view
            assert f"b __neverd_aarch64_code_{base + hot + 12:x}" in view, view
        struct.pack_into("<I", data, slow + 9 * 4, NOP)
        write()
        view = decompile(caller)
        assert "__builtin_trap" in view, view
        struct.pack_into("<I", data, slow + 9 * 4, frame[9])


def check_kernel_calls(neverd, folder, start, base, *, elf=False):
    caller, cancel, note, failure, panic = (
        start + n for n in (0xC0, 0x100, 0x110, 0x120, 0x140))
    switches, context, finish = (start + n for n in (0x160, 0x1A0, 0x1B0))
    # Keep unrelated x1/x2 values live at both calls. The int result of
    # hrtimer_cancel feeds the bool argument of rcu_note_context_switch.
    instructions = (BTI, PUSH_LR, 0xD2800061, 0xD2800082,
                    branch(caller + 16, cancel) | 1 << 31,
                    0x7100001F, 0x1A9F07E0, 0xD28000A1, 0xD28000C2,
                    branch(caller + 36, note) | 1 << 31, POP_LR, RET)
    # A non-returning call ends the function before the next entry's data.
    # Only the name in x0 is an argument to the original fortify_panic.
    terminal = (BTI, PUSH_LR, 0xD2800061, branch(failure + 12, panic) | 1 << 31)
    # Save prev in a stack slot across the mm switch. Each call takes only
    # x0 despite the other live registers. Dereference the returned rq.
    switch_calls = (BTI, 0xA9BE7BFD, 0xF9000BE1, 0xD2800082,
                    branch(switches + 16, context) | 1 << 31,
                    0xF9400BE0, 0xD2800061, 0xD2800082,
                    branch(switches + 32, finish) | 1 << 31,
                    0xF9400000, 0xA8C27BFD, RET)
    idle = start + 0x1C0
    repeat = start + 0x200
    # The optional prefix and the loop independently preserve x27 in
    # the same slot. A third save is on a terminal stack-check edge.
    saved_loop = (BTI, 0xA9BE7BFD, 0x340000A2,  # cbz w2, loop
                  0xF9000BFB, 0x2A0003FB, 0x11000760, 0xF9400BFB,
                  cbz_w1(repeat + 28, repeat + 56),
                  0xF9000BFB, 0x2A0003FB, 0x11000760, 0x51000421,
                  0xF9400BFB, branch(repeat + 52, repeat + 28),
                  0x35000080, 0x52800000, 0xA8C27BFD, RET, 0xF9000BFB,
                  branch(repeat + 76, start + 0x540) | 1 << 31)
    symbols = [(caller, "scheduler_calls", instructions),
               (repeat, "repeat_save", saved_loop),
               (idle, "do_idle", (BTI, 0xD5384100, RET)),  # scratch x0 = sp_el0
               (cancel, "hrtimer_cancel", (BTI, 0xB9400000, RET)),
               (note, "rcu_note_context_switch", (BTI, RET)),
               (failure, "checked_failure", terminal),
               (panic, "fortify_panic", (BTI, 0xD61F0200)),
               (switches, "switch_calls", switch_calls),
               (context, "check_and_switch_context", (BTI, RET)),
               (finish, "finish_task_switch", (BTI, 0xF9400000, RET))]
    data = make_image(start, contexts=True, version="6.1.93-android14-11-fixture",
                      indexed_kallsyms=True,
                      extra_symbols=[(at, "T" + name) for at, name, _ in symbols],
                      symbol_prefixes=("hrtimer_cancel", "Trcu_note_context_", "Tfortify_",
                                       "check_and_switch_", "Tfinish_task_"))
    for at, _, ops in symbols:
        struct.pack_into("<" + "I" * len(ops), data, at, *ops)
    struct.pack_into("<I", data, failure + len(terminal) * 4, 0xFFFFFFFF)
    path = folder / ("schedule.vmlinux" if elf else "schedule.Image")
    options = []
    if elf:
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=[
            (name, 0x12, 1, at, 4 * len(ops)) for at, name, ops in symbols]))
    else:
        path.write_bytes(data)
        options = ["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    output = folder / "schedule.c"
    for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
        def decompile(entry):
            proc = subprocess.run([neverd, "decompile", str(path), *options, *route,
                                   f"--func={base + entry:#x}", "-o", str(output)],
                                  text=True, capture_output=True)
            assert proc.returncode == 0, proc.stderr
            return output.read_text()

        source = decompile(caller)
        assert "__builtin_trap" not in source, source
        loop = decompile(idle)
        assert re.search(r"\bvoid do_idle\((?:void)?\)", loop) and "return " not in loop, loop
        saved = decompile(repeat)
        assert "__stack_chk_fail();" in saved and "__builtin_trap" not in saved, saved
        assert re.search(r"\bint32_t hrtimer_cancel\(hrtimer\*[^,)]*\);", source), source
        assert re.search(r"\bvoid rcu_note_context_switch\(uint8_t[^,)]*\);", source), source
        for name in ("hrtimer_cancel", "rcu_note_context_switch"):
            assert re.search(rf"(?m)^ +[^;\n]*\b{name}\([^,;\n]+\);", source), source
        dead = decompile(failure)
        assert re.search(r"(?m)^ +fortify_panic\([^,;\n]+\);", dead), dead
        assert "_Noreturn" in dead or "__builtin_unreachable()" in dead, dead
        assert "__builtin_trap" not in dead, dead
        switched = decompile(switches)
        assert "__builtin_trap" not in switched, switched
        assert re.search(r"\bvoid check_and_switch_context\(mm_struct\*[^,)]*\);", switched), switched
        assert re.search(r"(?m)^ +check_and_switch_context\([^,;\n]+\);", switched), switched
        # LLVMC can spell the opaque pointer result as void*. Both routes
        # must use that result as the address of the following load.
        result = r"(?:rq|void)" if route else "rq"
        assert re.search(rf"\b{result}\* finish_task_switch\(task_struct\*[^,)]*\);", switched), switched
        call = re.search(r"(?m)^ +(\w+) = [^;\n]*\bfinish_task_switch\([^,;\n]+\);", switched)
        assert call and re.search(rf"\*\(u?int64_t \*\){call[1]}\b", switched[call.end():]), switched


def check_instrumented_calls(neverd, folder):
    path, output = folder / "instrumented.Image", folder / "instrumented.c"
    start, base = 0x400, 0x640000
    spin, release, rcu, asan, dynamic, log = 0x100, 0x120, 0x140, 0x160, 0x180, 0x1A0
    scheduler, wrapper, atomic, trace = 0x200, 0x240, 0x280, 0x300
    fmt = 0x380
    symbols = [(spin, "T_raw_spin_unlock_irq"), (release, "Tlock_release"),
               (rcu, "trcu_eqs_enter_common"), (asan, "T__asan_load4_noabort"),
               (dynamic, "T__asan_storeN_noabort"), (log, "Tprintk"),
               (scheduler, "t__schedule"), (wrapper, "Tcall_atomic"),
               (atomic, "T__ll_sc_atomic_fetch_add"), (atomic + 40, "Tafter_atomic"),
               (trace, "Ttrace_calls"), (fmt, "rmessage")]
    data = make_image(start, version="4.14.285", extra_symbols=symbols)

    def words(at, *ops):
        struct.pack_into(f"<{len(ops)}I", data, at, *ops)

    def call(at, to):
        return branch(at, to) | 1 << 31

    def message(at):
        delta = fmt - at
        return 0x10000000 | ((delta & 3) << 29) | ((delta >> 2) << 5)

    # The unused nested slot in x1 does not shift the address out of x2.
    words(spin, RET)
    words(release, 0xF9000002, RET)
    words(rcu, 0x52800020, RET)
    words(asan, RET)
    words(dynamic, RET)
    words(log, RET)
    data[fmt:fmt + 5] = b"x=%d\0"
    # The physical word spill retains only a byte of parameter data.
    words(scheduler, PUSH_LR, 0xD10043FF, 0xB9000FE0, call(scheduler + 12, rcu),
          0xB9400FE8, 0x12000101, 0xD538D089, 0xB9000121, 0x910043FF, POP_LR, RET)
    # Keep x8 live through an LL/SC helper which saves and restores it.
    words(wrapper, PUSH_LR, 0xAA0203E8, call(wrapper + 8, atomic),
          0xB9000100, POP_LR, RET)
    words(atomic, 0xF81F0FE8, 0xF9800031, 0x885F7C30, 0x0B000211, 0x8808FC31,
          0x35FFFFA8, 0xD5033BBF, 0x2A1003E0, 0xF84107E8, RET)
    words(trace, PUSH_LR, call(trace + 4, asan), 0xD538D080, 0x52800201,
          call(trace + 16, dynamic), 0xD538D080, call(trace + 24, spin),
          0xD538D080, 0xAA1E03E2, call(trace + 36, release),
          message(trace + 40), 0x528000E1, call(trace + 48, log),
          message(trace + 52), 0x52800101, call(trace + 60, log), POP_LR, RET)
    path.write_bytes(data)
    cmd = [neverd, "decompile", str(path), "--loader=binary", "--processor=aarch64",
           f"--load-base={base:#x}", "-o", str(output)]
    for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
        def decompile(at):
            proc = subprocess.run([*cmd, *route, f"--func={base + at:#x}"],
                                  text=True, capture_output=True)
            assert not proc.returncode, proc.stderr
            return output.read_text()

        source = decompile(scheduler)
        assert "uint8_t preempt" in source and "rcu_eqs_enter_common();" in source, source
        assert "__builtin_trap" not in source, source
        source = decompile(wrapper)
        assert "__ll_sc_atomic_fetch_add(" in source and "__builtin_trap" not in source, source
        source = decompile(trace)
        assert "void __asan_load4_noabort(uint64_t" in source, source
        assert re.search(r"void __asan_storeN_noabort\(uint64_t[^,]*, uint64_t", source), source
        assert len(re.findall(r"(?m)^ +(?:\w+ = )?printk\(", source)) == 2, source
        assert "__builtin_trap" not in source, source
        # Keeping the symbol but changing the actual restore to x9 must
        # not make x8 a preserved register.
        changed = bytearray(data)
        struct.pack_into("<I", changed, atomic + 32, 0xF84107E9)
        path.write_bytes(changed)
        assert "__builtin_trap" in decompile(wrapper)
        # A build that tests the user flag still receives an argument.
        changed = bytearray(data)
        struct.pack_into("<III", changed, rcu, 0x35000040, 0x52800020, RET)
        path.write_bytes(changed)
        source = decompile(scheduler)
        assert re.search(r"(?m)^ +rcu_eqs_enter_common\([^)]+", source), source
        if not route:
            # HighC must not invent the upper bytes of an observed word.
            changed = bytearray(data)
            struct.pack_into("<I", changed, scheduler + 20, 0x2A0803E1)  # mov w1,w8
            path.write_bytes(changed)
            assert "__builtin_trap" in decompile(scheduler)
        path.write_bytes(data)


def check_legacy_calls(neverd, folder):
    start, base = 0x1000, 0x530000
    path, output = folder / "old.Image", folder / "old.c"
    caller, warning, finish, switch, frame = (
        start + n for n in (0xC0, 0x100, 0x120, 0x140, 0x180))
    filename, fmt = start + 0x200, start + 0x220

    def adr(reg, pc, target):
        delta = (target - pc) & 0x1FFFFF
        return 0x10000000 | (delta & 3) << 29 | (delta >> 2) << 5 | reg

    def source(at, route):
        subprocess.run([neverd, "decompile", str(path), "--loader=binary",
                        "--processor=aarch64", f"--load-base={base:#x}", *route,
                        f"--func={base + at:#x}", "-o", str(output)],
                       check=True, capture_output=True)
        return output.read_text()

    for tainted, spec, count in ((False, b"no arguments", 3), (False, b"cpu %d", 4),
                                 (False, b"%d: %d", 5), (True, b"cpu %d", 5),
                                 (False, b"%", 8)):
        name = "warn_slowpath_fmt" + ("_taint" if tainted else "")
        symbols = [(caller, "Tcall_warning"), (warning, "T" + name),
                   (finish, "tfinish_task_switch"), (switch, "Tswitch_tasks"),
                   (frame, "Tpublish_frame"), (filename, "R__start_rodata"),
                   (fmt + 32, "R__end_rodata")]
        data = make_image(start, contexts=True, version="3.16.0",
                          extra_symbols=symbols, layout="absolute")
        struct.pack_into("<32s32s", data, filename, b"kernel/test.c", spec)
        # Set all of x0..x7 locally. Only the format tells which slots the
        # warning actually reads. A malformed format proves no such bound.
        ops = [BTI, PUSH_LR, adr(0, caller + 8, filename), 0x528000E1,
               0x52800042, 0x52800063, 0x52800084, 0x52800025,
               0x528000C6, 0x528000E7, branch(caller + 40, warning) | 1 << 31,
               0x52800000, POP_LR, RET]
        slot = 3 if tainted else 2
        ops[2 + slot] = adr(slot, caller + (2 + slot) * 4, fmt)
        struct.pack_into(f"<{len(ops)}I", data, caller, *ops)
        # Save the unnamed register tail and pass the save area onward.
        struct.pack_into("<8I", data, warning, 0xA9BC7BFD,
                         NOP if tainted else 0xF9000FE3, 0xA90217E4, 0xA9031FE6,
                         0x910083E4 if tainted else 0x910063E3,
                         0xD63F0100, 0xA8C47BFD, RET)
        struct.pack_into("<II", data, finish, BTI, RET)
        struct.pack_into("<7I", data, switch, BTI, PUSH_LR, 0x52800020,
                         0x52800041, branch(switch + 16, finish) | 1 << 31, POP_LR, RET)
        # Save fp/lr and publish the record before calling an observer.
        # Its first word holds the caller's FP, not this frame or an unknown.
        struct.pack_into("<8I", data, frame, BTI, 0xA9BE7BFD, 0x910003FD,
                         0xF900001D, 0xF9400408, 0xD63F0100, 0xA8C27BFD, RET)
        path.write_bytes(data)
        for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
            call = source(caller, route)
            prefix = re.search(rf"(?m)^(?:extern )?void {name}\((.*), \.\.\.\);", call)
            assert prefix and len(prefix[1].split(",")) == slot + 1, (spec, call)
            assert prefix[1].split(",")[1].strip() == "int32_t", (spec, call)
            args = re.search(rf"(?m)^ +(?:\w+ = )?{name}\((.*)\);", call)
            assert args and args[1].count(",") + 1 == count, (spec, call)
            if count == 4:
                changed = source(switch, route)
                assert re.search(r"void finish_task_switch\(rq\*[^,]*, task_struct\*", changed), changed
                saved = source(frame, route)
                assert "__builtin_frame_address(1)" in saved and "__builtin_trap" not in saved, saved

    # A callback sees two nested joins for x2. A clobber at the inner join
    # is not a third argument. Rewriting w2 after the void call supplies it.
    # A callback loaded in x2 is not itself an extra argument when a
    # clobbered x3 had initially made that slot look like a gap.
    for supplied, target_in_x2 in ((False, False), (True, False), (False, True)):
        prior = start + 0x170
        data = make_image(start, contexts=True, version="4.19.0",
                          extra_symbols=[(caller, "Ttest_callback"),
                                         (prior, "Ttick_nohz_idle_exit")])
        reg = 3 if target_in_x2 else 2
        invoke = (0xF9400262, 0xD63F0040) if target_in_x2 else (0xD63F0260,)
        ops = (BTI, 0xA9BE7BFD, 0xA90153F3, 0xAA0003F3, 0xAA0103F4,
               0x37000094, branch(caller + 24, prior) | 1 << 31,
               0x52800082 if supplied else NOP, 0x14000002, 0x52800040 | reg,
               0x36080054, 0x52800060 | reg, 0x52800020, 0x52800041, *invoke,
               0xA94153F3, 0xA8C27BFD, RET)
        struct.pack_into(f"<{len(ops)}I", data, caller, *ops)
        struct.pack_into("<III", data, prior, BTI, 0xD5384100 | reg, RET)
        path.write_bytes(data)
        for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
            text = source(caller, route)
            assert "__builtin_trap" not in text, text
            call = re.search(r"(?m)^ +.*__neverd_aarch64_raw_call\(.*\)\("
                             r"(?:\(int64_t\))?1, (?:\(int64_t\))?2(, [^,;]+)?\);", text)
            assert call and bool(call[1]) == supplied, text


def check_idle_calls(neverd, folder, start, base, *, elf=False):
    caller = start + 0xC0
    names = ("arch_cpu_idle_enter", "tick_nohz_idle_enter",
             "cpuhp_report_idle_dead", "default_idle_call", "preempt_schedule",
             "tick_nohz_idle_restart_tick", "tick_nohz_idle_retain_tick",
             "arch_cpu_idle_exit", "rcu_nocb_flush_deferred_wakeup",
             "ct_idle_enter", "ct_idle_exit",
             "flush_smp_call_function_queue")
    helpers = [(start + 0x180 + i * 16, name) for i, name in enumerate(names)]
    choose, select, expired = start + 0x110, start + 0x260, start + 0x280
    retain = next(at for at, name in helpers if name == "tick_nohz_idle_retain_tick")
    # x0 and x1 carry the driver and device. x2 addresses a local byte
    # initialized to true. The governor can clear it through cpuidle_select.
    choice = (BTI, 0xA9BE7BFD, 0x52800028, 0x910073E2, 0x390073E8,
              branch(choose + 20, select) | 1 << 31, 0x394073E8, 0x35000048,
              branch(choose + 32, retain) | 1 << 31, 0x52800000, 0xA8C27BFD, RET)
    # Forward the three input registers unchanged through an indirect call.
    delegate = (BTI, PUSH_LR, 0xD5384108, 0xF9401D08, 0xD63F0100, POP_LR, RET)
    path = folder / ("wakeup.vmlinux" if elf else "wakeup.Image")
    options = [] if elf else ["--loader=binary", "--processor=aarch64",
                              f"--load-base={base:#x}"]
    output = folder / "wakeup.c"
    for version, public in (("4.16.0", False), ("4.17.0", False),
                            ("5.15.164-android13-8", False),
                            ("5.18.0", False), ("5.19.0", True),
                            ("unknown", False), ("6.1.93-android14-11", True),
                            ("7.2.0-rc9", True)):
        ops = [BTI, PUSH_LR]
        for at, name in helpers:
            if name == "flush_smp_call_function_queue" and not public:
                ops.append(0x52800020)  # mov w0, #1 (warn_cpu_offline)
            ops.append(branch(caller + 4 * len(ops), at) | 1 << 31)
        ops.extend((POP_LR, RET))
        symbols = [(caller, "idle_calls", ops), (choose, "choose_tick", choice),
                   (select, "cpuidle_select", delegate),
                   (expired, "tick_check_broadcast_expired", (BTI, 0x52800020, RET))]
        # The 5.15 private implementation tests its boolean input before
        # performing a side effect. A bare ret would consume no arguments.
        private_queue = (BTI, 0x36000040, DSB, RET)  # tbz w0, #0, .+8
        promoted = version.startswith("5.15.")
        for at, name in helpers:
            private = name == "flush_smp_call_function_queue" and not public
            if private and promoted:
                name += ".llvm.739561"
            symbols.append((at, name, private_queue if private else (BTI, RET)))
        data = make_image(start, contexts=True, version=version,
                          indexed_kallsyms=public,
                          extra_symbols=[(at, "T" + name) for at, name, _ in symbols],
                          symbol_prefixes=("Tarch_cpu_idle_", "Ttick_nohz_idle_",
                                           "Tcpuhp_report_", "Tdefault_idle_", "Tcpuidle_",
                                           "Tpreempt_schedule",
                                           "Trcu_nocb_", "Tflush_smp_call_function_",
                                           "Tct_idle_", "Ttick_check_"))
        for at, _, body in symbols:
            struct.pack_into("<" + "I" * len(body), data, at, *body)
        if elf:
            data = linked_elf(data, start, base, contexts=True, extra_symbols=[
                (name, 0x12, 1, at, 4 * len(body)) for at, name, body in symbols])
        path.write_bytes(data)
        for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
            def decompile(entry):
                proc = subprocess.run([neverd, "decompile", str(path), *options, *route,
                                       f"--func={base + entry:#x}", "-o", str(output)],
                                      text=True, capture_output=True)
                assert proc.returncode == 0, proc.stderr
                source = output.read_text()
                assert "__builtin_trap" not in source, source
                return source

            if version == "4.16.0":
                choice_source = decompile(choose)
                assert re.search(r"(?m)^ +[^;\n]*\bcpuidle_select\([^,;\n]+,[^,;\n]+\);",
                                 choice_source), choice_source
            elif public or version == "4.17.0":
                timer = decompile(expired)
                assert re.search(r"int32_t tick_check_broadcast_expired\((?:void)?\)", timer), timer
                choice_source = decompile(choose)
                assert re.search(r"(?m)^ +[^;\n]*\bcpuidle_select\([^,;\n]+,[^,;\n]+,"
                                 r"[^,;\n]*&[^,;\n]+\);", choice_source), choice_source
                assert "if (" in choice_source, choice_source
                assert "tick_nohz_idle_retain_tick();" in choice_source, choice_source

            source = decompile(caller)
            for name in names if public else names[:-1]:
                assert f"void {name}(void);" in source, source
                assert re.search(rf"(?m)^ +{name}\(\);", source), source
            if not public:
                # Without release evidence the raw loader cannot select a prototype.
                queue = (f"sub_{base + helpers[-1][0]:X}" if not elf and version == "unknown"
                         else "flush_smp_call_function_queue")
                if promoted:
                    queue += "_llvm_739561"
                    assert re.search(rf"\bvoid {queue}\(uint8_t\)", source), source
                    assert '"flush_smp_call_function_queue.llvm.739561"' in source, source
                assert re.search(rf"\b{queue}\((?:\(u?int\d+_t\))?(?:\(\(int8_t\)1\)|1)\);",
                                 source), source


def check_exclusive_cursor(neverd, folder, start, base):
    # Materialize a per-CPU address before the retry block. The loop uses
    # an address temporary, not the original image constant.
    data = make_image(start, percpu=bool(base), recovery=True, version="5.10.209")
    caller, counter = start + 0x520, start + 0x554
    adr_x10 = 0x1000000A | (((counter - caller) >> 2) << 5)
    setup = (adr_x10, 0xD538D089, 0x8B0A0129)  # mrs x9,tpidr_el1; add x9,x9,x10
    exclusive = (0x885F7D28, 0x11000508, 0x880B7D28, 0x35FFFFAB)  # ldxr/add/stxr/cbnz
    lse = (0x52800028, 0xB828012B, 0xB828012B)  # mov w8,#1; ldadd w8,w11,[x9] twice
    for ops, expected in ((exclusive, "__builtin_arm_strex("), (lse, "__atomic_fetch_add(")):
        code = (*setup, *ops, RET)
        struct.pack_into("<" + "I" * len(code), data, caller, *code)
        path = folder / ("counter-lse.Image" if ops == lse else "counter.Image")
        path.write_bytes(data)
        opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
        for i, text in enumerate(kernel_sources(neverd, opts, base + caller, folder / "counter.c")):
            assert expected in text, text
            if i == 0:
                storage = f"g_{base + counter:X}_bytes"
                decl = re.search(rf"_Alignas\((\d+)\) unsigned char {storage}\[(\d+)\]", text)
                use = re.search(rf"&{storage}\[(\d+)\]", text)
                assert decl and use and int(decl[1]) >= 4, text
                assert int(use[1]) == (base + counter) % int(decl[1]), text
                assert int(decl[2]) >= int(use[1]) + 4, text


def check_entry_word_join(neverd, folder, start, base, *, elf=False):
    # Neither testing w0 nor merging its incoming value with a void-call
    # clobber writes a result. A later write to w0 is a real definition.
    path = folder / ("entry.vmlinux" if elf else "entry.Image")
    helper = start + 0x2A0
    functions = [(helper, "Tpreempt_schedule_notrace", (BTI, 0x910003E0, RET))]
    cases = (("update_flags", False, False),
             ("update_flags_and_report", False, True),
             ("update_mask", True, False))
    for i, (name, wide, returns_value) in enumerate(cases):
        at = start + 0xC0 + i * 0x60
        # Save w0 or x0, take two independent paths to the scheduler,
        # then update the system register, not x0.
        code = (BTI, 0xA9BF7BF3, 0xAA0003F3 if wide else 0x2A0003F3,
                0xB4000053 if wide else 0x34000053,
                branch(at + 16, helper) | 1 << 31, 0x36000053,
                branch(at + 24, helper) | 1 << 31,
                0xD5300249, 0xD5100249,  # mrs/msr mdscr_el1
                0x528001A0 if returns_value else NOP, 0xA8C17BF3, RET)
        functions.append((at, "T" + name, code))
    data = make_image(start, contexts=True, version="6.12.0",
                      extra_symbols=[(at, name) for at, name, _ in functions])
    for at, _, code in functions:
        struct.pack_into("<" + "I" * len(code), data, at, *code)
    opts = [str(path)]
    if elf:
        data = linked_elf(data, start, base, contexts=True, extra_symbols=[
            (name[1:], 0x12, 1, at, 4 * len(code)) for at, name, code in functions])
    else:
        opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
    path.write_bytes(data)
    for (at, name, _), (_, _, returns_value) in zip(functions[1:], cases):
        for text in kernel_sources(neverd, opts, base + at, folder / "entry.c"):
            result = r"(?:u?int\d+_t|int)" if returns_value else "void"
            symbol = rf"(?:{name[1:]}|sub_{base + at:X})"
            assert re.search(rf"\b{result}\s+{symbol}\([^)]*arg0\)", text), text
            assert text.count("preempt_schedule_notrace();") >= 2, text
            if returns_value:
                assert re.search(r"\breturn (?:0xD|13);", text), text
            assert '__arm_wsr64("mdscr_el1",' in text, text
            assert "__builtin_trap" not in text and "no recovered" not in text, text


def check_idle_poll_return_join(neverd, folder, start, base, *, elf=False):
    schedule, untyped = start + 0x2A0, start + 0x2B0
    first_poll = start + 0xC0
    bodies = []
    for i, (callee, result, returns_value) in enumerate((
        (schedule, (), False),
        (schedule, (0xD5384102, 0xB9401040, add_w0(3)), True),
        (untyped, (), True),
    )):
        poll = first_poll + i * 0x60
        exit_ = poll + 40
        # The return PHI joins the current-task pointer used by LDR, the
        # value tested by CBZ, the trace bit tested by TBZ, or a call clobber.
        cbz_x0 = 0xB4000000 | (((exit_ - poll - 24) // 4) << 5)
        tbz_w0 = 0x36000000 | (((exit_ - poll - 32) // 4) << 5)
        ops = (BTI, PUSH_LR, 0xD5384100, 0xB9401001,  # mrs x0, then ldr w1
               cbz_w1(poll + 16, exit_), 0xF9400400, cbz_x0,
               0xD345FC00, tbz_w0, branch(poll + 36, callee) | 1 << 31,
               0xD50343FF, *result, POP_LR, RET)  # msr daifclr, #3
        bodies.append((poll, ops, returns_value))

    # Both predecessors of RET carry the same w0 set before the branch.
    # Each barrier keeps the result register unchanged.
    early = first_poll + 3 * 0x60
    bodies.append((early, (BTI, 0xD5384102, 0xB9401040, add_w0(3), 0xB9400841,
                           cbz_w1(early + 20, early + 32), DSB,
                           branch(early + 28, early + 36), ISB, RET), True))

    # Two predecessors carry the same x0 from MRS. The third clobbers x0
    # in the void helper. The PHI has the same SSA operand on two edges.
    reused = first_poll + 4 * 0x60
    exit_ = reused + 40
    tbnz_w1 = 0x37000001 | (((32 - 20) // 4) << 5)
    bodies.append((reused, (BTI, PUSH_LR, 0xD5384100, 0xB9401001,
                            cbz_w1(reused + 16, exit_), tbnz_w1,
                            branch(reused + 24, schedule) | 1 << 31,
                            branch(reused + 28, exit_), ISB, NOP,
                            0xD50343FF, POP_LR, RET), False))

    helpers = ((schedule, "tpreempt_schedule_notrace", (BTI, 0x910003E0, RET)),
               (untyped, "tuntyped_poll_helper", (BTI, 0x528001A0, RET)))
    check_idle_poll_bodies(neverd, folder, start, base, elf, bodies, helpers,
                          combined=(early, reused), computed=(early,))

    # Both exits must fit the source word. A high-half literal on just
    # one exit prevents narrowing the selected body or an omitted callee.
    literals = []
    for i, other in enumerate((0x52800040, 0xD2C00020)):  # w0 = 2; x0 = 1 << 32
        poll = first_poll + i * 0x60
        ops = (BTI, 0xD5384101, cbz_w1(poll + 8, poll + 20),
               0x52800020, RET, other, RET)
        literals.append((poll, ops, True))
    check_idle_poll_bodies(neverd, folder, start, base, elf, literals, [],
                          result_types=("int32_t", "u?int64_t"))

    # A disabled tracepoint leaves a private frame address after idle
    # exit. Writing w0 afterwards defines a result instead.
    idle_exit = start + 0x240
    frames = []
    for i, result in enumerate((NOP, 0x52800020)):
        poll = first_poll + i * 0x60
        ops = (BTI, PUSH_LR, branch(poll + 8, idle_exit) | 1 << 31,
               0x910003E0, result, POP_LR, RET)
        frames.append((poll, ops, bool(i)))
    check_idle_poll_bodies(neverd, folder, start, base, elf, frames,
                          [(idle_exit, "trcu_idle_exit", (BTI, RET))],
                          combined=(first_poll,), result_types=("void", "int32_t"))

    # A tracepoint guard tests an image address minus one in x0. The
    # other arm ends in a void call. Neither arm sets an integer result
    # unless w0 is explicitly rewritten at the join.
    guards = []
    for i, result in enumerate((NOP, 0x52800020)):
        poll = first_poll + i * 0x60
        displacement = (BANNER_OFFSET - (poll + 8)) & 0x1FFFFF
        adr_x0 = 0x10000000 | (displacement & 3) << 29 | (displacement >> 2) << 5
        ops = (BTI, PUSH_LR, adr_x0, 0x92820001, 0xD1000400,
               0xEB01001F, 0x54000048, branch(poll + 28, idle_exit) | 1 << 31,
               result, POP_LR, RET)
        guards.append((poll, ops, bool(i)))
    # The helper must actually clobber x0, not just have a void declaration.
    check_idle_poll_bodies(neverd, folder, start, base, elf, guards,
                          [(idle_exit, "tct_idle_exit", (BTI, 0x910003E0, RET))],
                          result_types=("void", "int32_t"))
    poll, ops, _ = guards[0]
    check_idle_poll_bodies(neverd, folder, start, base, elf, [(poll, ops, True)],
                          [(idle_exit, "tct_idle_exit", (BTI, RET))])


def check_idle_poll_shared_graph(neverd, folder, start, base, *, elf=False):
    poll, helper = start + 0xC0, start + 0x220

    def tbz(site, target, bit):
        return 0x36000001 | bit << 19 | (((target - site) // 4) << 5)

    # Two inner PHIs share the original x0, and each also receives a
    # clobber from a known void function. The outer PHI joins their results.
    nested = (BTI, PUSH_LR, 0xD5384100, 0xB9401001,
              tbz(poll + 16, poll + 36, 0), tbz(poll + 20, poll + 28, 1),
              branch(poll + 24, helper) | 1 << 31,
              DSB, branch(poll + 32, poll + 48), tbz(poll + 36, poll + 44, 2),
              branch(poll + 40, helper) | 1 << 31,
              ISB, 0xD50343FF, POP_LR, RET)
    check_idle_poll_bodies(neverd, folder, start, base, elf, [(poll, nested, False)],
                          [(helper, "tpreempt_schedule_notrace", (BTI, 0x910003E0, RET))],
                          combined=(poll,))

    # One arm calls a void helper that preserves x0. The earlier w0 write
    # reaches the return and the caller consumes it.
    preserved = (BTI, PUSH_LR, 0xD5384102, 0xB9401040, add_w0(3),
                 0xB9400841, cbz_w1(poll + 24, poll + 36),
                 branch(poll + 28, helper) | 1 << 31,
                 branch(poll + 32, poll + 40), DSB, POP_LR, RET)
    check_idle_poll_bodies(neverd, folder, start, base, elf, [(poll, preserved, True)],
                          [(helper, "ttick_nohz_idle_exit", (BTI, ISB, RET))],
                          combined=(poll,), computed=(poll,))


def check_idle_poll_loop(neverd, folder, start, base, *, elf=False):
    poll, helper = start + 0xC0, start + 0x220
    # The trace stub leaves PWR_EVENT_EXIT in w0. Only the second
    # implementation installs a result before authenticating LR.
    traces = []
    for i, extra in enumerate(((), (0x52800020,))):
        at = poll + i * 0x80
        code = (BTI, PACIASP, PUSH_LR, 0x12800000, 0x52800001,
                branch(at + 20, helper) | 1 << 31, *extra, POP_LR, AUTIASP, RET)
        traces.append((at, code, bool(extra)))
    check_idle_poll_bodies(neverd, folder, start, base, elf, traces,
                          [(helper, "ttrace_cpu_idle_rcuidle.193", (BTI, RET))],
                          result_types=("void", "int32_t"))
    push_x19_lr, pop_x19_lr = 0xA9BF7BF3, 0xA8C17BF3
    sub_w19_one = 0x71000673
    tbnz_w19_bit1 = 0x37000013 | (1 << 19) | (2 << 5)

    # With zero trips x0 is scratch. The backedge carries that same value
    # or the clobber of the void call. Use w19 for the bounded loop counter.
    forwarded = (BTI, push_x19_lr, 0xD5384100, 0xB9401013,
                 0x34000013 | (5 << 5), tbnz_w19_bit1,
                 branch(poll + 24, helper) | 1 << 31, sub_w19_one,
                 0x54000001 | ((-3 & 0x7FFFF) << 5), 0xD50343FF, pop_x19_lr, RET)
    check_idle_poll_bodies(neverd, folder, start, base, elf, [(poll, forwarded, False)],
                          [(helper, "tpreempt_schedule_notrace", (BTI, 0x910003E0, RET))],
                          combined=(poll,))

    # Here every trip updates w0 after the optional x0-preserving call.
    # The zero-trip exit still returns the initial w0 value.
    updated = (BTI, push_x19_lr, 0xD5384102, 0xB9401040, 0xB9400853,
               0x34000013 | (6 << 5), tbnz_w19_bit1,
               branch(poll + 28, helper) | 1 << 31, add_w0(3), sub_w19_one,
               0x54000001 | ((-4 & 0x7FFFF) << 5), 0xD50343FF, pop_x19_lr, RET)
    check_idle_poll_bodies(neverd, folder, start, base, elf, [(poll, updated, True)],
                          [(helper, "ttick_nohz_idle_exit", (BTI, ISB, RET))],
                          combined=(poll,))

    # The void helper counts calls in memory and overwrites x0 with sp.
    # Every trip then computes w0 from w19. Zero trips return the word
    # loaded at entry.
    rewritten = (BTI, push_x19_lr, 0xD5384102, 0xB9401040, 0xB9400853,
                 0x34000013 | (5 << 5), branch(poll + 24, helper) | 1 << 31,
                 0x11000E60, sub_w19_one, 0x54000001 | ((-3 & 0x7FFFF) << 5),
                 0xD50343FF, pop_x19_lr, RET)
    clobber = (BTI, 0xD5384101, 0xB9402022, 0x11000442, 0xB9002022,
               0x910003E0, RET)
    check_idle_poll_bodies(neverd, folder, start, base, elf, [(poll, rewritten, True)],
                          [(helper, "tpreempt_schedule_notrace", clobber)],
                          combined=(poll,), required_void_call="preempt_schedule_notrace")


def check_idle_poll_bodies(neverd, folder, start, base, elf, bodies, helpers, *,
                           combined=(), computed=(), required_void_call=None,
                           result_types=()):
    path = folder / ("idle.vmlinux" if elf else "idle.Image")
    symbols = [(offset, name, 4 * len(ops)) for offset, name, ops in helpers]
    for i, (poll, ops, _) in enumerate(bodies):
        symbols.extend(((poll, f"tcpu_idle_poll.isra.{i + 7}", 4 * len(ops)),
                        (poll + 0x40, f"Tidle_caller_{i}", 24)))
    data = make_image(start, contexts=True, version="6.12.0",
                      extra_symbols=[(offset, name) for offset, name, _ in symbols])

    def words(offset, *instructions):
        struct.pack_into("<" + "I" * len(instructions), data, offset, *instructions)

    for offset, _, ops in helpers:
        words(offset, *ops)
    for poll, ops, returns_value in bodies:
        words(poll, *ops)
        caller = poll + 0x40
        words(caller, BTI, PUSH_LR, branch(caller + 8, poll) | 1 << 31,
              add_w0(2) if returns_value else 0x528002E0, POP_LR, RET)

    common = []
    if elf:
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=[
            (name[1:], 0x12, 1, offset, size) for offset, name, size in symbols]))
    else:
        path.write_bytes(data)
        common = ["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]

    for route in ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"]):
        def source(entry, *more):
            output = folder / "idle.c"
            proc = subprocess.run([neverd, "decompile", str(path), *common, *route, *more,
                                   f"--func={base + entry:#x}", "-o", str(output)],
                                  capture_output=True, text=True)
            assert proc.returncode == 0, proc.stderr
            return output.read_text()

        for i, (poll, _, returns_value) in enumerate(bodies):
            name = rf"cpu_idle_poll[._]isra[._]{i + 7}"
            result = r"(?:u?int\d+_t|int)" if returns_value else "void"
            if result_types:
                result = result_types[i]
            declaration = rf"\b{result}\s+{name}\((?:void)?\)"
            call = (rf"(?:=|\breturn)\s+[^;\n]*{name}\(\)" if returns_value
                    else rf"(?m)^\s+{name}\(\);")
            caller = source(poll + 0x40)
            body = source(poll)
            assert re.search(declaration, caller), caller
            assert f'__asm__("cpu_idle_poll.isra.{i + 7}")' in caller, caller
            assert re.search(declaration, body), body
            assert "__builtin_trap" not in caller + body, caller + body
            assert re.search(call, caller), caller
            if returns_value:
                assert re.search(r"\breturn\s+[^;\s]", body), body
            if required_void_call:
                callee = re.escape(required_void_call)
                assert re.search(rf"\bvoid\s+{callee}\((?:void)?\);", body), body
                assert re.search(rf"(?m)^\s+{callee}\(\);", body), body
            if poll in computed:
                assert re.search(r"\+\s+(?:0x)?3[UuLl]*\b", body), body
            if not route and poll in combined:
                with_callees = source(poll + 0x40, "--callees")
                assert re.search(declaration + r"\s*\{", with_callees), with_callees
                assert re.search(call, with_callees), with_callees
                assert "__builtin_trap" not in with_callees, with_callees


def check_kernel_termination(neverd, folder, *, elf):
    """A terminal call must not decode the next entry's type word."""
    start, base = 0x240, 0x780000
    entry, target = start + 0xE0, start + 0x120
    names = (("panic", True), ("do_exit", True), ("do_exit_helper", False),
             ("_RNvNtCs123_4core9panicking9panic_fmt", True),
             ("_RNvNtCs123_4core9panicking10panic_info", False))
    for name, terminal in names:
        symbols = [(entry, "Ttest_terminal_call"), (target, "T" + name)]
        data = make_image(start, contexts=True, version="6.12.0", extra_symbols=symbols)
        body = [BTI, PUSH_LR, branch(entry + 8, target) | 1 << 31]
        tail = [0xFFFFFFFF] if terminal else [0xD28005E0, POP_LR, RET]  # mov x0, #47
        struct.pack_into(f"<{len(body + tail)}I", data, entry, *body, *tail)
        struct.pack_into("<II", data, target, BTI, 0xD61F0200 if terminal else RET)
        path = folder / (name + (".vmlinux" if elf else ".Image"))
        if elf:
            entries = [("test_terminal_call", 0x12, 1, entry,
                        4 * (len(body) if terminal else len(body + tail))),
                       (name, 0x12, 1, target, 8)]
            path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=entries))
            opts = [str(path)]
        else:
            path.write_bytes(data)
            opts = [str(path), "--loader=binary", "--processor=aarch64",
                    f"--load-base={base:#x}"]
        for text in kernel_sources(neverd, opts, base + entry, folder / "terminal.c"):
            assert "__builtin_trap" not in text, text
            assert bool(re.search(r"\b(?:47|0x2F)\b", text, re.I)) == (not terminal), text
            assert bool(re.search(r"\breturn\b", text)) == (not terminal), text


def check_nop_callback(neverd, folder, *, elf):
    """A capability callback removes a branch; its body is not patch storage."""
    start, base = 0x240, 0x780000
    entry, callback = start + 0x60, start + 0x310
    site, record = entry + 4, start + TABLE_OFFSET + 12
    name = "alt_cb_patch_nops"
    for case in ("valid", "unknown", "interior", "no-bit", "nonzero-length", "overlap"):
        symbol = "other_patch" if case == "unknown" else name
        data = make_image(start, layout="pc-relative", version="6.12.0",
                          extra_symbols=[(callback, "T" + symbol),
                                         (callback + 16, "Tafter_patch")])
        struct.pack_into("<I", data, site, branch(site, entry + 16))
        # One-word fixture: mov w8, #0x201f; movk w8, #0xd503, lsl #16; str w8, [x2]; ret.
        struct.pack_into("<4I", data, callback, 0x528403E8, 0x72BAA068, 0xB9000048, RET)
        target = callback + (4 if case == "interior" else 0)
        cap = 27 if case == "no-bit" else 0x801B
        struct.pack_into("<iiHBB", data, record, site - record, target - (record + 4),
                         cap, 4, 4 if case == "nonzero-length" else 0)
        if case == "overlap":
            struct.pack_into("<i", data, record + 12, site - (record + 12))
        path = folder / (case + (".vmlinux" if elf else ".Image"))
        if elf:
            path.write_bytes(linked_elf(data, start, base, merge_table=True,
                                        extra_symbols=[(symbol, 0x12, 1, callback, 16)]))
            opts = [str(path)]
        else:
            path.write_bytes(data)
            opts = [str(path), "--loader=binary", "--processor=aarch64",
                    f"--load-base={base:#x}"]
        for text in kernel_sources(neverd, opts, base + entry, folder / "callback.c"):
            assert ("__alternative_applied" in text) == (case == "valid"), (case, text)
            if case == "valid":
                assert re.search(r'"i"\(\s*(?:27|0x0*1b)[uUlL]*\s*\)', text, re.I), text
                assert re.search(r"\b(?:17|0x11)\b", text, re.I), text
                assert re.search(r"\b(?:29|0x1d)\b", text, re.I), text


def check_alternatives(neverd):
    with tempfile.TemporaryDirectory() as directory:
        for elf in (False, True):
            check_nop_callback(neverd, Path(directory), elf=elf)
            check_kernel_termination(neverd, Path(directory), elf=elf)
    for start, base in [(0x140, 0), (0x220, 0x510000)]:
        with tempfile.TemporaryDirectory() as directory:
            check(neverd, Path(directory), start, base)
            check_context_registers(neverd, Path(directory), start, base)
            check_embedded_address_and_call(neverd, Path(directory), start, base)
            check_raw_bss(neverd, Path(directory), start, base)
            check_smccc(neverd, Path(directory), start, base,
                        idle_result=bool(base), rela=bool(base))
        with tempfile.TemporaryDirectory() as directory:
            check(neverd, Path(directory), start, base + 0x10000, elf=True)
            check_context_registers(neverd, Path(directory), start, base + 0x10000, elf=True)
            check_smccc(neverd, Path(directory), start, base + 0x10000,
                        idle_result=bool(base), elf=True)


def check_calls(neverd):
    with tempfile.TemporaryDirectory() as directory:
        check_instrumented_calls(neverd, Path(directory))
    with tempfile.TemporaryDirectory() as directory:
        check_legacy_calls(neverd, Path(directory))
        check_guest_exit(neverd, Path(directory))
        check_cold_fragment(neverd, Path(directory), 0x220, 0x530000)
        check_stripped_nvhe(neverd, Path(directory), 0x140)
        check_register_state(neverd, Path(directory), 0x140, 0)
        check_register_state(neverd, Path(directory), 0x220, 0x530000, elf=True)
        check_kernel_calls(neverd, Path(directory), 0x140, 0)
        check_kernel_calls(neverd, Path(directory), 0x220, 0x530000, elf=True)
        check_idle_calls(neverd, Path(directory), 0x140, 0)
        check_idle_calls(neverd, Path(directory), 0x220, 0x530000, elf=True)
        check_exclusive_cursor(neverd, Path(directory), 0x140, 0)
        check_entry_word_join(neverd, Path(directory), 0x140, 0)
        check_entry_word_join(neverd, Path(directory), 0x220, 0x530000, elf=True)
        check_idle_poll_return_join(neverd, Path(directory), 0x140, 0)
        check_idle_poll_return_join(neverd, Path(directory), 0x220, 0x530000, elf=True)
        check_idle_poll_shared_graph(neverd, Path(directory), 0x140, 0)
        check_idle_poll_shared_graph(neverd, Path(directory), 0x220, 0x580000, elf=True)
        check_idle_poll_loop(neverd, Path(directory), 0x140, 0)
        check_idle_poll_loop(neverd, Path(directory), 0x220, 0x580000, elf=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", required=True)
    parser.add_argument("--group", choices=("Alternatives", "Calls", "Kallsyms"))
    args = parser.parse_args()
    if args.group in (None, "Alternatives"):
        check_alternatives(args.neverd)
    if args.group in (None, "Calls"):
        check_calls(args.neverd)
    if args.group in (None, "Kallsyms"):
        with tempfile.TemporaryDirectory() as directory:
            check_raw_kernel_platform(args.neverd, Path(directory))
            check_patchable_entries(args.neverd, Path(directory))
            check_kernel_signature_entries(args.neverd, Path(directory))
            check_kallsyms_layouts(args.neverd, Path(directory))
            check_legacy_bss(args.neverd, Path(directory))
            check_flat_sections(args.neverd, Path(directory))
            check_efi_sections(args.neverd, Path(directory))
            check_startup_bss(args.neverd, Path(directory))
            check_early_boot_tables(args.neverd, Path(directory))
            check_legacy_bug(args.neverd, Path(directory))
            check_text_only_contracts(args.neverd, Path(directory))
            check_boot_page(args.neverd, Path(directory))
            for elf in (False, True):
                check_boot_transfer(args.neverd, Path(directory), elf=elf)
                check_mops(args.neverd, Path(directory), elf=elf)


if __name__ == "__main__":
    main()
