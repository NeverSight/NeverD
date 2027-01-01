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
               boot_entry=None, total_symbols=None, banner_offset=BANNER_OFFSET):
    """Write a flat Image with embedded kallsyms and linked alt_instr records."""
    table_offset = (RECOVERY_TABLE_OFFSET if recovery else
                    CONTEXT_TABLE_OFFSET if contexts else TABLE_OFFSET)
    data = bytearray(start + table_offset + (0x1A0 if recovery else 0xC0))
    if magic:
        struct.pack_into("<I", data, 0x38, 0x644D5241)
    banner = f"Linux version {version} (fixture)\n\0".encode()
    data[banner_offset:banner_offset + len(banner)] = banner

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

    symbols = [(0, "T_text"), (banner_offset, "Rlinux_banner"),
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
                                 banner_offset - bug_end, 99, flags)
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
            symbols.append((banner_offset, "Rlinux_banner"))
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
        assert re.search(r"\buint64_t\s+cpu_logical_map\(uint32_t\s+\w+\)", cpu_map), cpu_map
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

    def source(offset, *route, action="decompile"):
        output = folder / "recovery.c"
        subprocess.run([neverd, action, str(path), "--loader=binary",
                        "--processor=aarch64", f"--load-base={base:#x}",
                        f"--func={base + start + offset:#x}", *route,
                        "-o", str(output)], capture_output=True, text=True, check=True)
        return output.read_text()

    # Same immediate, different __bug_table flags. FAST must follow a
    # verified WARN through the return without resurrecting a fatal BUG.
    dead = source(0x5D0, action="fast-decompile")
    live = source(0x5E0, action="fast-decompile")
    assert "execution stops here" in dead and "return " not in dead, dead
    assert 'brk #0x800" ::: "memory"' in live and "__builtin_trap" not in live, live
    assert re.search(r"\breturn\s+(?:43|0x2B)\b", live, re.I), live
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
    # Alternate inline and out-of-line words, including one exactly
    # eight bytes long. Keep an alias in the same group.
    for length in (7, 8, 9, 32):
        prefix = "t" + "p" * (length - 1)
        name = prefix[1:] + "_token"
        write([(at, "t" + name), (at, "tother_name"), (at + len(body), "Tafter")],
              modern_kallsyms=True, symbol_prefixes=("tother_name", prefix, "Tafter"))
        rows = matches(pattern([name]))
        assert [r["name"] for r in rows] == [name], rows

    # The uncompressed limit includes the type byte. Use the last
    # dictionary token followed by one short token at the exact limit.
    prefix = "t" + "x" * 510
    prefixes = ("unused",) * 15 + (prefix,)
    for suffix in ("a", "ab"):
        name = prefix[1:] + suffix
        write([(at, "t" + name), (at + len(body), "Tafter")],
              modern_kallsyms=True, symbol_prefixes=prefixes)
        rows = matches(pattern([name]))
        assert [r["name"] for r in rows] == ([name] if suffix == "a" else []), rows


def check_embedded_functions(neverd, folder):
    path, output = folder / "kernel", folder / "embedded.c"
    base, btf, jt = 0x640000, 0x800, 0x600
    common = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    # A defined FUNC, an extern, two ambiguous definitions and a unique
    # definition whose spelling names two different addresses.
    strings = bytearray(b"\0")
    records = bytearray(struct.pack("<III", 0, 13 << 24, 0))  # void (void)
    for name, linkage in (("typed_leaf", 0), ("external", 2), ("ambiguous", 0),
                          ("ambiguous", 1), ("repeated", 0), ("guarded", 1)):
        records.extend(struct.pack("<III", len(strings), 12 << 24 | linkage, 1))
        strings.extend(name.encode() + b"\0")
    table = (struct.pack("<HBBIIIII", 0xEB9F, 1, 0, 24, 0, len(records), len(records),
                         len(strings)) + records + strings)
    suffix = "0123456789abcdef" * 2
    symbols = [(0x200, "ttyped_leaf"), (0x210, "Texternal"), (0x220, "tambiguous"),
               (0x230, "trepeated"), (0x240, "trepeated"), (0x250, "tlabel_only"),
               (0x260, "Tguarded"), (0x280, "tmarked"), (0x290, "tmarked.cold"),
               (0x2A0, "tother.cfi"), (0x2B0, "Tafter"),
               (0x300, f"tlegacy${suffix}"), (0x310, "tshort_first"),
               (0x310, f"tshort_first.{suffix}"), (0x320, f"tlong_first.{suffix}"),
               (0x320, "tlong_first"), (0x330, "t$d.2"),
               (0x340, "tbad$1234"), (0x350, "talias_a"), (0x350, "talias_b"),
               (jt, "T__cfi_jt_start"), (jt, "ttyped_leaf.cfi_jt"),
               (jt + 4, "Tother"), (jt + 12, "twrong.cfi_jt"),
               (jt + 16, "T__cfi_jt_end"), (btf, "D__start_rodata"),
               (btf, "R__start_BTF"), (btf + len(table), "R__stop_BTF"),
               (btf + len(table), "R__end_rodata")]

    def build(*extra, labels=symbols):
        data = make_image(0x1000, extra_symbols=labels + list(extra), modern_kallsyms=True)
        data[btf:btf + len(table)] = table
        for at in range(0x200, 0x260, 16):
            struct.pack_into("<II", data, at, add_w0(7), RET)
        # The return before the symbol cannot certify an interior PAC.
        struct.pack_into("<6I", data, 0x25C, RET, cbz_w1(0x260, 0x270), PACIASP,
                         add_w0(3), AUTIASP, RET)
        for at in (0x280, 0x290, 0x2A0, *range(0x300, 0x360, 16)):
            struct.pack_into("<III", data, at, BTI, add_w0(11), RET)
        struct.pack_into("<IIII", data, jt, branch(jt, 0x200), BTI,
                         branch(jt + 8, 0x2A0), branch(jt + 12, 0x200))
        return data

    def listed(data):
        path.write_bytes(data)
        rows = json.loads(subprocess.check_output([neverd, "funcs", *common, "--json"]))
        return {int(row["addr"], 16) - base: row for row in rows}

    # The vector's own BL skips its link, which branches to itself.
    # A second, ordinary caller must still supply a function entry.
    def vector(local="ttramp_vectors", anchor="T__entry_tramp_text_start",
               loop=0x14000000, system=0xD538203E, add=0x91400BDE, *,
               extra=(), caller=False, patch=None):
        labels = [(0x800, local), (0x800, anchor), (0x1000, "ttramp_exit"),
                  *extra]
        data = make_image(0x2000, extra_symbols=labels, modern_kallsyms=True)
        struct.pack_into("<6I", data, 0xC1C, 0x94000002, loop, system, add, NOP, RET)
        if caller:
            struct.pack_into("<II", data, 0x480,
                             branch(0x480, 0xC24) | 0x80000000, RET)
        if patch is not None:
            slot, dest = 0x2000 + TABLE_OFFSET, 0x2000 + REPLACEMENT_OFFSET
            struct.pack_into("<iiHBB", data, slot, patch - slot,
                             dest - slot - 4, 37, 4, 4)
            struct.pack_into("<I", data, dest, NOP)
        return listed(data)

    assert 0xC24 not in vector()
    assert 0xC24 not in vector("Ttramp_vectors")
    assert 0xC24 not in vector(patch=0xC2C)
    for options in (dict(local="tother"), dict(anchor="Tother"), dict(loop=0x14000001),
                    dict(system=0xD538203D), dict(add=0x91400BDF),
                    dict(extra=[(0xC20, "tother")]), dict(caller=True),
                    dict(patch=0xC1C), dict(patch=0xC28)):
        assert 0xC24 in vector(**options), options

    rows = listed(build())
    assert rows[0x200]["name"] == "typed_leaf" and rows[0x200]["size"] == 0, rows
    assert all(at not in rows for at in (0x210, 0x220, 0x230, 0x240, 0x250, 0x264)), rows
    assert rows[0x260]["name"] == "guarded" and rows[0x280]["name"] == "marked", rows
    assert rows.get(0x290, {}).get("name") != "marked.cold", rows
    assert rows[0x300]["name"] == f"legacy${suffix}", rows
    assert rows[0x310]["name"] == "short_first" and rows[0x320]["name"] == "long_first", rows
    for at in (0x330, 0x340, 0x350):
        assert rows.get(at, {}).get("name_origin", "synthesized") == "synthesized", rows
    assert rows[jt]["name"] == "typed_leaf.cfi_jt" and rows[jt]["size"] == 4, rows
    assert rows[jt + 4]["name"] == "other" and rows[jt + 4]["size"] == 8, rows
    assert jt + 12 not in rows, rows
    # An entry marker and a unique text spelling can share the linker
    # boundary. Keep strong definitions ahead of a single weak alias.
    groups = {
        0x360: ("T__sched_text_start", "Tdispatch"),
        0x370: ("Tidle", "T__cpuidle_text_end", "T__lock_text_start"),
        0x380: ("T__lock_text_end", "T__kprobes_text_start", "Tprobe"),
        0x390: ("Tenter", "T__noinstr_text_start"),
        0x3A0: ("Tactual", "Wfallback"),
        0x3B0: ("Wsubstitute", "Tprimary"),
        0x3C0: ("Tfirst", "Tsecond"),
        0x3D0: ("Tglobal_name", "tlocal_name"),
        0x3E0: ("Wone", "Wtwo"),
        0x3F0: ("Wshared", "Tbody", "talso_here"),
        0x400: ("T__sched_text_end",),
        0x410: ("T__custom_text_start", "Tcustom"),
        0x420: ("T__irqentry_text_start", "Tno_marker"),
        0x430: ("Tmember", "Walias_one", "Walias_two"),
        0x440: ("Tnamed", "t__lock_text_end"),
        jt + 16: ("Tpast_slots",),
    }
    shared = build(*((at, name) for at, names in groups.items() for name in names))
    for at in groups:
        struct.pack_into("<III", shared, at, NOP if at == 0x420 else BTI, add_w0(8), RET)
    marked = listed(shared)
    expected = {0x360: "dispatch", 0x370: "idle", 0x380: "probe", 0x390: "enter",
                0x3A0: "actual", 0x3B0: "primary", jt + 16: "past_slots"}
    for at in groups:
        if at in expected:
            assert marked[at]["name"] == expected[at], marked
        else:
            assert marked.get(at, {}).get("name_origin", "synthesized") == "synthesized", marked

    # A function can start at the end of init text. The jump requires
    # its own exact alias at that address and an entry instruction.
    for at, pad, name, match in ((0x380, BTI, "twrong", True),
                                 (0x380, NOP, "twrong", False),
                                 (0x37C, BTI, "twrong", False),
                                 (0x380, BTI, "tunrelated", False)):
        boundary = build((0x380, "T_einittext"), (at, name))
        struct.pack_into("<Q", boundary, 16, 0x3000)
        struct.pack_into("<3I", boundary, 0x380, pad, add_w0(7), RET)
        struct.pack_into("<I", boundary, jt + 12, branch(jt + 12, 0x380))
        slot = listed(boundary).get(jt + 12, {})
        assert (slot.get("name") == "wrong.cfi_jt") == match, slot
        if match:
            assert slot["size"] == 4, slot
    path.write_bytes(build())
    for action in ("decompile", "fast-decompile"):
        result = subprocess.run([neverd, action, *common, "--no-debug", "--func=typed_leaf",
                                 "-o", str(output)], check=True, stderr=subprocess.PIPE)
        assert b"Loading debug symbols" not in result.stderr, result.stderr
        text = output.read_text()
        assert "typed_leaf(" in text and "return " in text, text

    # The local hash alias establishes only the entry it shares with
    # the plain name. A second alias or a different binding disqualifies it.
    pair = f"trepeated.{suffix}"
    for at, other in ((0x230, 0x240), (0x240, 0x230)):
        copies = listed(build((at, pair)))
        assert copies[at]["name"] == "repeated" and other not in copies, copies
    for aliases in ((pair[:-1],), (pair[:-1] + "g",), ("T" + pair[1:],),
                    ("w" + pair[1:],), (pair, "talias"), (pair, pair)):
        copies = listed(build(*((0x230, name) for name in aliases)))
        assert 0x230 not in copies and 0x240 not in copies, copies

    # Without the hash alias a reached call from a closed caller can
    # identify the unaliased copy it calls.
    for target, skipped, alias in ((0x230, False, False), (0x230, True, False),
                                    (0x234, False, False), (0x230, False, True)):
        extra = [(0x380, "tlocal_caller"), (0x390, "tnext_local")]
        if alias:
            extra.append((0x230, "talias"))
        data = build(*extra)
        struct.pack_into("<6I", data, 0x380, BTI, RET if skipped else NOP,
                         branch(0x388, target) | 0x80000000, RET, BTI, RET)
        calls = listed(data)
        assert (calls.get(0x230, {}).get("name") == "repeated") == (
            target == 0x230 and not skipped and not alias), calls
        assert calls.get(0x240, {}).get("name") != "repeated", calls

    # A local and a global can share a BTF spelling at different
    # addresses. Test both orders. Calling the global proves its name
    # only with a complete caller, a closed callee and no other alias.
    def repeated_global(at, *, alias=False, skipped=False, last=RET, weak=False):
        binding = "Wrepeated" if weak else "Trepeated"
        labels = [(addr, binding if addr == at else name) for addr, name in symbols]
        extra = [(0x380, "tcaller"), (0x390, "tnext_caller")]
        if alias:
            extra.append((at, "tother"))
        image = build(*extra, labels=labels)
        struct.pack_into("<4I", image, at, add_w0(7), NOP, NOP, last)
        struct.pack_into("<6I", image, 0x380, BTI, RET if skipped else NOP,
                         branch(0x388, at) | 0x80000000, RET, BTI, RET)
        return image

    for at in (0x230, 0x240):
        calls = listed(repeated_global(at))
        assert calls[at]["name"] == "repeated" and calls[at]["size"] == 16, calls
        for options in (dict(alias=True), dict(skipped=True), dict(weak=True),
                        dict(last=branch(at + 12, at))):
            calls = listed(repeated_global(at, **options))
            assert calls.get(at, {}).get("name") != "repeated", calls

    # A closed caller can establish which copy a repeated BTF spelling
    # names. Only a separate complete walk gives the callee a length.
    def called(target=0x250, *, alias=False, skipped=False, last=RET):
        labels = [(0x380, "tlocal_caller"), (0x390, "tnext_local")]
        if alias:
            labels.append((0x250, "tother_label"))
        image = build(*labels)
        struct.pack_into("<6I", image, 0x380, BTI, RET if skipped else NOP,
                         branch(0x388, target) | 0x80000000, RET, BTI, RET)
        struct.pack_into("<4I", image, 0x250, add_w0(7), NOP, NOP, last)
        return image

    data = called(0x230)
    assert listed(data)[0x230]["size"] == 0
    struct.pack_into("<4I", data, 0x230, add_w0(7), NOP, NOP, RET)
    assert listed(data)[0x230]["size"] == 16

    # A named copy can contain a patch. Check both possible paths.
    # A replacement placed after RET must be fully outside the body.
    slot, dest = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
    for alternative, size in ((add_w0(3), 16), (branch(dest, 0x23C), 16),
                              (branch(dest, 0x240), 0)):
        patched = bytearray(data)
        struct.pack_into("<iiHBB", patched, slot, 0x234 - slot, dest - slot - 4, 37, 4, 4)
        struct.pack_into("<I", patched, dest, alternative)
        assert listed(patched)[0x230]["size"] == size
    for word, size in ((NOP, 12), (cbz_w1(0x234, 0x23C), 0),
                       (branch(0x234, 0x23C) | 0x80000000, 0)):
        stored = bytearray(data)
        struct.pack_into("<iiHBB", stored, slot, 0x1004 - slot, 0x23C - slot - 4, 37, 4, 4)
        struct.pack_into("<3I", stored, 0x234, word, RET, NOP)
        assert listed(stored)[0x230]["size"] == size

    # A label with no entry can bound the preceding caller. A patch
    # owner has a size already, so check that exact span independently.
    # These two proofs can distinguish repeated BTF names only.
    def bounded_call(target=0x230, *, owner=False, skipped=False, patch=None):
        data = called(target, skipped=skipped)
        if not owner:
            struct.pack_into("<I", data, 0x390, add_w0(1))
        if owner or patch:
            record, storage = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
            site = 0x388 if patch in ("call", "unknown") else 0x384
            struct.pack_into("<iiHBB", data, record, site - record, storage - record - 4,
                             37, 4, 4)
            struct.pack_into("<I", data, storage,
                             add_w0(2) if patch in ("data", "unknown") else NOP)
            if owner and not patch:
                struct.pack_into("<I", data, site, branch(site, 0x38C))
        return listed(data)

    for args in ({}, dict(owner=True), dict(patch="data")):
        calls = bounded_call(**args)
        assert calls[0x380]["size"] == 16 and calls[0x230]["name"] == "repeated", calls
        assert 0x240 not in calls, calls
        if not args.get("owner"):
            assert 0x390 not in calls, calls
        # Ordinary call discovery can still see the BL. Neither the
        # label nor a length may come from these weaker caller bounds.
        target = bounded_call(0x250, **args).get(0x250)
        if target:
            assert target["name_origin"] == "synthesized" and target["size"] == 0, target
    for args in (dict(skipped=True), dict(target=0x234), dict(owner=True, patch="call"),
                 dict(patch="unknown"), dict(owner=True, patch="unknown")):
        target = bounded_call(**args).get(0x230)
        if target:
            assert target["name_origin"] == "synthesized" and target["size"] == 0, target

    # Without a unique FUNC, require a sole strong label and a closed
    # body with a reachable return. A newly named body cannot name another.
    data = called()
    struct.pack_into("<I", data, 0x254, branch(0x254, 0x230) | 0x80000000)
    calls = listed(data)
    assert calls[0x250]["name"] == "label_only" and calls[0x250]["size"] == 16, calls
    assert calls.get(0x230, {}).get("name") != "repeated", calls
    hole = called()
    struct.pack_into("<I", hole, 0x254, RET)
    for data in (called(0x254), called(alias=True), called(skipped=True), hole,
                 called(last=branch(0x25C, 0x250))):
        calls = listed(data)
        assert calls.get(0x250, {}).get("name") != "label_only", calls

    # A final block can jump to a return on an earlier, reachable path.
    # Neither a loop alone nor a return hidden in unreachable bytes counts.
    def back_edge(target=0x254, *, first=cbz_w1(0x250, 0x25C), middle=RET):
        image = called(last=branch(0x25C, target))
        struct.pack_into("<3I", image, 0x250, first, add_w0(7), middle)
        return image

    recovered = listed(back_edge())[0x250]
    assert recovered["name"] == "label_only" and recovered["size"] == 16, recovered
    for image in (back_edge(0x25C), back_edge(0x260), back_edge(middle=NOP),
                  back_edge(0x250, first=branch(0x250, 0x25C))):
        assert listed(image).get(0x250, {}).get("name") != "label_only"

    # With inline checks, an observed type word can independently bound
    # the body. For an unobserved word require a strong next definition.
    def inline_call(next_label="Tother", *, gap=0x1234ABCD, change=None):
        labels = [(0x250, "tlabel_only"), (0x260, next_label), (0x270, "tend"),
                  (0x380, "tlocal_caller"), (0x390, "tnext_local"),
                  (btf, "D__start_rodata"), (btf, "R__start_BTF"),
                  (btf + len(table), "R__stop_BTF"), (btf + len(table), "R__end_rodata")]
        data = make_image(0x1000, version="6.12.0", extra_symbols=labels, modern_kallsyms=True)
        data[btf:btf + len(table)] = table
        struct.pack_into("<6I", data, 0x380, BTI, NOP,
                         branch(0x388, 0x250) | 0x80000000, RET, BTI, RET)
        struct.pack_into("<6I", data, 0x250, add_w0(7), NOP, RET, gap, BTI, RET)
        type_id = 0x1234ABCD
        struct.pack_into("<8I", data, 0x700, 0xB85FC130,
                         0x72800011 | (type_id & 0xFFFF) << 5,
                         0x72A00011 | (type_id >> 16) << 5, 0x6B11021F,
                         0x54000040, 0xD4304520, 0xD63F0120, RET)
        if change:
            struct.pack_into("<I", data, *change)
        return data

    for image in (inline_call(), inline_call("Tguarded", gap=add_w0(3))):
        entry = listed(image)[0x250]
        assert entry["name"] == "label_only" and entry["size"] == 12, entry
    for image in (inline_call(gap=add_w0(3)), inline_call("tguarded", gap=add_w0(3)),
                  inline_call(change=(0x714, NOP)), inline_call(change=(0x258, NOP)),
                  inline_call(change=(0x254, cbz_w1(0x254, 0x25C))),
                  inline_call("Tguarded", gap=branch(0x25C, 0x260)),
                  inline_call("Tguarded", gap=add_w0(3), change=(0x714, NOP))):
        assert listed(image).get(0x250, {}).get("name") != "label_only"

    record, replacement = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
    for site, storage in ((0x388, replacement), (0x254, replacement), (0x1004, 0x258)):
        data = called()
        struct.pack_into("<iiHBB", data, record, site - record, storage - record - 4,
                         37, 4, 4)
        calls = listed(data)
        assert calls.get(0x250, {}).get("name") != "label_only", calls

    # A bad type at the end invalidates the entire optional table. A
    # missing type source must leave independently marked entries intact.
    bad = build()
    struct.pack_into("<I", bad, btf + 24 + len(records) - 4, 0xFFFFFFFF)
    for data in (bad, build((btf, "R__start_BTF"))):
        rows = listed(data)
        assert 0x200 not in rows and rows[0x280]["name"] == "marked", rows
    # The physical branch can still be found by ordinary discovery. A
    # duplicate marker cannot certify a CFI name or the size of its slot.
    unproven = listed(build((jt, "T__cfi_jt_start"))).get(jt)
    if unproven:
        assert unproven["name_origin"] == "synthesized" and unproven["size"] == 0, unproven


def check_embedded_parameters(neverd, folder):
    path, output = folder / "kernel", folder / "typed.c"
    jt, btf, base = 0x600, 0x800, 0x540000
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}",
            "--no-debug"]
    strings = bytearray(b"\0")

    def name(text):
        at = len(strings)
        strings.extend(text.encode() + b"\0")
        return at

    records = bytearray(struct.pack("<4I", name("int"), 1 << 24, 4, 0x01000020))
    records.extend(struct.pack("<3I", 0, 2 << 24, 0))  # void *
    records.extend(struct.pack("<7I", 0, 13 << 24 | 2, 1, name("owner"), 2,
                               name("flags"), 1))
    records.extend(struct.pack("<6I", 0, 13 << 24, 1, 0, 13 << 24, 0))
    entries = [(0x200, "Ttake_flags"), (0x210, "tlocal_only"), (0x220, "Wweak_only"),
               (0x230, "Thas_alias"), (0x240, "Ttwo_addresses"),
               (0x250, "Ttwo_addresses"), (0x260, "Ttwo_types"),
               (0x270, "Ttest_third"), (0x280, "Tload_and_test"),
               (0x290, "Tbranch_on_third"), (0x2A0, "Ttest_loaded"),
               (0x2B0, "Tfixed_status"), (0x2C0, "Tnotify_done"),
               (0x2D0, "Ttest_first"), (0x2E0, "tsend_flags.cfi"),
               (0x2F0, "tcheck_third.cfi"), (0x300, "tweak_slot.cfi")]
    slots = [(jt + 4, "ttake_flags.cfi_jt"), (jt + 8, "Tsend_flags"),
             (jt + 16, "Tcheck_third"), (jt + 20, "Wweak_slot"),
             (jt + 24, "tlocal_only.cfi_jt")]
    symbols = entries + slots + [(0x230, "Tsome_alias"), (jt, "T__cfi_jt_start"),
                                 (jt + 28, "T__cfi_jt_end"), (btf, "D__start_rodata"),
                                 (btf, "R__start_BTF")]
    for text in ("take_flags", "local_only", "weak_only", "has_alias",
                 "two_addresses", "two_types", "two_types", "test_third",
                 "load_and_test", "branch_on_third", "test_loaded",
                 "send_flags", "check_third", "weak_slot"):
        # Some producers use FUNC_STATIC even for exported definitions.
        records.extend(struct.pack("<3I", name(text), 12 << 24, 3))
    for text, proto in (("fixed_status", 4), ("notify_done", 5), ("test_first", 5)):
        records.extend(struct.pack("<3I", name(text), 12 << 24 | 1, proto))
    table = (struct.pack("<HBBIIIII", 0xEB9F, 1, 0, 24, 0, len(records), len(records),
                         len(strings)) + records + strings)
    symbols += [(btf + len(table), "R__stop_BTF"), (btf + len(table), "D__end_rodata")]
    data = make_image(0x1000, extra_symbols=symbols, modern_kallsyms=True)
    for at, _ in entries:
        # Neither parameter is read. The body cannot invent these inputs.
        struct.pack_into("<III", data, at, BTI, 0x528000E0, RET)
    # The same name can belong to a different source definition. Testing
    # an incoming w2 disagrees with the two-argument declaration. Testing
    # the value just loaded into w2 does not.
    for at, first in ((0x270, BTI), (0x280, 0x39C00008), (0x2A0, 0xB9400002)):
        struct.pack_into("<4I", data, at, first, 0x7100045F, 0x1A9F07E0, RET)
    struct.pack_into("<4I", data, 0x290, BTI, 0x34000042, 0x528000E0, RET)
    # A test on live w0 rules out the empty declaration.
    struct.pack_into("<4I", data, 0x2D0, BTI, 0x34000040, 0x528000E0, RET)
    # Either side of the branch can carry the public name. A direct-only
    # implementation may omit BTI. Test its actual argument reads.
    struct.pack_into("<II", data, 0x2E0, 0x528000E0, RET)
    struct.pack_into("<4I", data, 0x2F0, BTI, 0x34000042, 0x528000E0, RET)
    struct.pack_into("<7I", data, jt, NOP, branch(jt + 4, 0x200), BTI,
                     branch(jt + 12, 0x2E0), branch(jt + 16, 0x2F0),
                     branch(jt + 20, 0x300), branch(jt + 24, 0x210))
    data[btf:btf + len(table)] = table
    path.write_bytes(data)
    for mode in ("decompile", "fast-decompile"):
        for at, _ in entries + slots:
            subprocess.run([neverd, mode, *opts, f"--func={base + at:#x}", "-o", str(output)],
                           check=True)
            text = output.read_text()
            if at == 0x200:
                assert re.search(r"take_flags\([^)]*owner[^)]*,[^)]*flags", text), text
                assert "return " in text and "Prototype unknown" not in text, text
                if mode == "decompile":
                    assert re.search(r"int32_t take_flags\(void\s*\*\s*owner, int32_t flags\)", text), text
            elif at in (0x2A0, 0x2E0, jt + 4, jt + 8):
                assert "owner" in text and "flags" in text, (at, text)
            elif at == 0x2B0:
                assert re.search(r"\bint32_t fixed_status\((?:void)?\)", text), text
                assert "return " in text and "Prototype unknown" not in text, text
            elif at == 0x2C0:
                assert re.search(r"\bvoid notify_done\((?:void)?\)", text), text
                assert not re.search(r"\breturn\s+[^;]", text), text
            elif at == 0x2D0:
                assert not re.search(r"\bvoid test_first\((?:void)?\)", text), text
            else:
                assert "owner" not in text and "flags" not in text, (at, text)


def kcfi_definitions(*, first=None, second=None, local_type=5, public_type=4, extra=(),
                     conflict=False, duplicate=False, private=False, global_btf=None,
                     third=None, between=False, rodata=0x800):
    strings = bytearray(b"\0")

    def name(text):
        at = len(strings)
        strings.extend(text.encode() + b"\0")
        return at

    records = bytearray(struct.pack("<4I", name("int"), 1 << 24, 4, 0x01000020))
    records.extend(struct.pack("<4I", name("unsigned"), 1 << 24, 4, 32))
    records.extend(struct.pack("<3I", 0, 2 << 24, 0))  # void *
    for result, param, text in ((1, 1, "external"), (1, 1, "private_input"),
                                (1, 2, "private_input"), (1, 3, "private_input"),
                                (2, 1, "private_input")):
        records.extend(struct.pack("<5I", 0, 13 << 24 | 1, result, name(text), param))
    records.extend(struct.pack("<6I", name("node"), 4 << 24, 8, 0, 2 << 24, 9))
    records.extend(struct.pack("<5I", 0, 13 << 24 | 1, 1, name("external"), 10))
    first = first or ("tpublic_one" if private else "Tpublic_one")
    second = second or ("tpublic_two" if private else "Tpublic_two")
    third = third or ("tafter_private" if private else "Tthird")
    symbols = [(0x200, "tprevious"), (0x210, first), (0x220, "tlocal_hook"),
               (0x230, second), (0x240, third), (0x250, "tend_group"), *extra]
    for text, proto in (("public_one", public_type), ("public_two", public_type),
                        ("third", 6 if conflict else 4), ("local_hook", local_type)):
        if between and text == "third":
            records.extend(struct.pack("<3I", name("middle"), 12 << 24, 4))
        if proto:
            linkage = int(text == global_btf)
            records.extend(struct.pack("<3I", name(text), 12 << 24 | linkage, proto))
    if duplicate:
        records.extend(struct.pack("<3I", name("local_hook"), 12 << 24, 5))
    btf = 0x800
    table = (struct.pack("<HBBIIIII", 0xEB9F, 1, 0, 24, 0, len(records), len(records),
                         len(strings)) + records + strings)
    symbols += [(rodata, "D__start_rodata"), (btf, "R__start_BTF"),
                (btf + len(table), "R__stop_BTF"), (btf + len(table), "D__end_rodata")]
    data = make_image(0x1000, version="6.12.0", modern_kallsyms=True, extra_symbols=symbols)
    data[btf:btf + len(table)] = table
    type_id = 0x1234ABCD
    for at in range(0x200, 0x260, 0x10):
        # An unread parameter. The local definition precedes the second witness.
        struct.pack_into("<4I", data, at, BTI, 0x528000E0, RET, type_id)
    if not conflict and not private:
        struct.pack_into("<I", data, 0x23C, NOP)
    struct.pack_into("<8I", data, 0x700, 0xB85FC130,
                     0x72800011 | (type_id & 0xFFFF) << 5,
                     0x72A00011 | (type_id >> 16) << 5, 0x6B11021F,
                     0x54000040, 0xD4304520, 0xD63F0120, RET)
    return data


def kcfi_alternative(site=0x224, **options):
    data = kcfi_definitions(**options)
    record, storage = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
    struct.pack_into("<iiHBB", data, record, site - record, storage - record - 4,
                     37, 4, 4)
    struct.pack_into("<I", data, storage, branch(storage, 0x228))
    return data


def kcfi_after_storage(*, site=0x1004, storage=0x218, change=None, **options):
    data = kcfi_definitions(**options)
    record = 0x1000 + TABLE_OFFSET
    struct.pack_into("<iiHBB", data, record, site - record, storage - record - 4,
                     37, 4, 4)
    struct.pack_into("<2I", data, 0x214, RET, NOP)
    if change:
        struct.pack_into("<I", data, *change)
    return data


def check_kcfi_definitions(neverd, folder):
    path, output = folder / "kernel", folder / "kcfi.c"

    def listing(data, mode="fast-decompile"):
        path.write_bytes(data)
        subprocess.run([neverd, mode, str(path), "--loader=binary", "--processor=aarch64",
                        "--load-base=0x540000", "--no-debug", "--func=0x540220",
                        "-o", str(output)], check=True)
        return output.read_text()

    for mode in ("decompile", "fast-decompile"):
        for private in (False, True):
            text = listing(kcfi_definitions(private=private), mode)
            assert re.search(r"\bint32_t local_hook\(int32_t [^)]*private_input", text), text
            assert "external" not in text, text
        text = listing(kcfi_alternative(), mode)
        assert re.search(r"\bint32_t local_hook\(int32_t [^)]*private_input", text), text
        assert "external" not in text, text
        text = listing(kcfi_after_storage(), mode)
        assert re.search(r"\bint32_t local_hook\(int32_t [^)]*private_input", text), text
        assert "external" not in text, text
        for build in (kcfi_alternative, kcfi_after_storage):
            text = listing(build(private=True, third="tthird"), mode)
            assert re.search(r"\bint32_t local_hook\(int32_t [^)]*private_input", text), text
            assert "external" not in text, text

    def callback_pair(*, slots=(0x210, 0x220), change=None, patch=None,
                      origin=0xFFFF800012000000, at=0x780, **options):
        image = kcfi_definitions(private=True, rodata=0x780, **options)
        for pos in (0x228, 0x238, 0x248, 0x258):
            struct.pack_into("<2I", image, pos, NOP, RET)
        for i, addr in enumerate(slots):
            struct.pack_into("<Q", image, at + 8 * i, origin + addr if addr else 0)
        if change:
            struct.pack_into("<I", image, *change)
        if patch is not None:
            record, code = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
            struct.pack_into("<iiHBB", image, record, patch - record, code - record - 4,
                             37, 4, 4)
            struct.pack_into("<I", image, code, NOP)
        return image

    for mode in ("decompile", "fast-decompile"):
        for options in (dict(), dict(slots=(0x220, 0x210), at=0x7F0)):
            text = listing(callback_pair(**options), mode)
            assert re.search(r"\bint32_t local_hook\(int32_t [^)]*private_input", text), text
            assert "external" not in text, text
    # Two static prototypes need independent address evidence for both entries.
    for options in (dict(slots=()), dict(slots=(0x210,)), dict(slots=(0x220, 0x220)),
                    dict(slots=(0x210, 0, 0x220)), dict(slots=(0x210, 0x230, 0x220)),
                    dict(slots=(0x214, 0x220)), dict(slots=(0x210, 0x224)),
                    dict(at=0x778), dict(at=0x784), dict(origin=0), dict(origin=0x540000),
                    dict(extra=[(0x210, "talias")]), dict(first="Wpublic_one"),
                    dict(change=(0x24C, 0x1234ABCD)), dict(change=(0x210, NOP)),
                    dict(change=(0x218, NOP)), dict(change=(0x22C, NOP)),
                    dict(change=(0x718, NOP)), dict(duplicate=True), dict(local_type=6),
                    dict(public_type=11, local_type=7), dict(global_btf="local_hook"),
                    *(dict(patch=i) for i in (0x20C, 0x214, 0x21C, 0x224, 0x780, 0x78C))):
        text = listing(callback_pair(**options))
        assert "private_input" not in text and "external" not in text, (options, text)

    def mixed_kcfi(*, change=None, site=None, **options):
        options.setdefault("first", "Tpublic_one")
        image = kcfi_definitions(private=True, **options)
        # Only the three matching definitions carry this identifier.
        for at in (0x238, 0x248, 0x258):
            struct.pack_into("<2I", image, at, NOP, RET)
        if change:
            struct.pack_into("<I", image, *change)
        if site is not None:
            record, code = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
            struct.pack_into("<iiHBB", image, record, site - record,
                             code - (record + 4), 37, 4, 4)
            struct.pack_into("<I", image, code, NOP)
        return image

    for mode in ("decompile", "fast-decompile"):
        for options in (dict(), dict(first="tpublic_one", second="Tpublic_two")):
            text = listing(mixed_kcfi(**options), mode)
            assert re.search(r"\bint32_t local_hook\(int32_t [^)]*private_input", text), text
            assert "external" not in text, text
    # An extra occurrence matters even if its name cannot bind. Every
    # participating definition needs its own unpatched, closed body.
    for options in (dict(change=(0x24C, 0x1234ABCD)), dict(change=(0x238, RET)),
                    dict(change=(0x218, NOP)), dict(change=(0x224, 0x34000041)),
                    dict(change=(0x714, NOP)), dict(first="Wpublic_one"),
                    dict(extra=[(0x210, "Talias")]), dict(extra=[(0x230, "talias")]),
                    dict(local_type=6), dict(duplicate=True),
                    *(dict(change=(at, NOP)) for at in (0x210, 0x220, 0x230)),
                    *(dict(site=at) for at in (0x20C, 0x214, 0x21C, 0x224, 0x234))):
        text = listing(mixed_kcfi(**options))
        assert "private_input" not in text and "external" not in text, (options, text)

    # Changing the selected thread pointer preserves the fallthrough,
    # but the value still cannot support a local declaration.
    for at in (0x214, 0x224, 0x234):
        image = mixed_kcfi(site=at, change=(at, 0xD538D088))
        struct.pack_into("<I", image, 0x1000 + REPLACEMENT_OFFSET, 0xD53CD048)
        assert "private_input" not in listing(image)

    # All three ordinary members must bind before an additional local
    # can use the group. It must not raise the count or hide a conflict.
    for build in (kcfi_alternative, kcfi_after_storage):
        for options in (dict(conflict=True), dict(local_type=6), dict(second="Wpublic_two"),
                        dict(extra=[(0x240, "talias")]), dict(global_btf="local_hook")):
            text = listing(build(private=True, third="tthird", **options))
            assert "private_input" not in text and "external" not in text, (options, text)
        data = build(private=True, third="tthird")
        struct.pack_into("<I", data, 0x248, NOP)
        text = listing(data)
        assert "private_input" not in text and "external" not in text, text
    # The predecessor must close immediately before replacement storage.
    # Reject fallthrough and any transfer into the storage or type word.
    for change in ((0x214, NOP), (0x214, branch(0x214, 0x218)),
                   (0x214, branch(0x214, 0x21C)), (0x210, cbz_w1(0x210, 0x21C)),
                   (0x210, branch(0x210, 0x218) | 0x80000000),
                   (0x210, branch(0x210, 0x21C) | 0x80000000),
                   (0x21C, NOP), (0x220, NOP), (0x718, NOP)):
        text = listing(kcfi_after_storage(change=change))
        assert "private_input" not in text and "external" not in text, (change, text)
    for options in (dict(site=0x220), dict(site=0x21C), dict(storage=0x214),
                    dict(private=True), dict(duplicate=True), dict(local_type=6),
                    dict(second="Wpublic_two"), dict(global_btf="local_hook")):
        text = listing(kcfi_after_storage(**options))
        assert "private_input" not in text and "external" not in text, (options, text)
    # An alternative owner can use matching globals. Its provisional
    # size cannot contribute a private witness. Keep its landing pad fixed.
    for options in (dict(site=0x220), dict(private=True), dict(conflict=True),
                    dict(second="Wpublic_two"), dict(second="tpublic_two"),
                    dict(extra=[(0x220, "talias")]), dict(duplicate=True),
                    dict(global_btf="local_hook"), dict(local_type=6),
                    dict(public_type=11, local_type=7)):
        text = listing(kcfi_alternative(**options))
        assert "private_input" not in text and "external" not in text, (options, text)
    for at in (0x21C, 0x22C, 0x718):
        data = kcfi_alternative()
        struct.pack_into("<I", data, at, NOP)
        text = listing(data)
        assert "private_input" not in text and "external" not in text, (at, text)
    # With additional occurrences, all three private bodies are needed.
    # A public declaration cannot replace one or override a conflict.
    for options in (dict(second="Wpublic_two"), dict(second="Tpublic_two"),
                    dict(extra=[(0x210, "talias")]), dict(duplicate=True),
                    dict(global_btf="public_one"), dict(global_btf="local_hook"),
                    dict(public_type=11, local_type=7),
                    dict(third="Tthird", conflict=True),
                    dict(third="tthird", conflict=True),
                    *(dict(local_type=i) for i in (0, 6, 7, 8))):
        text = listing(kcfi_definitions(private=True, **options))
        assert "private_input" not in text and "external" not in text, (options, text)
    for at, word in ((0x21C, NOP), (0x22C, NOP), (0x218, NOP), (0x718, 0xD63F0140),
                     (0x234, 0x34000041), (0x238, NOP)):
        data = kcfi_definitions(private=True)
        struct.pack_into("<I", data, at, word)
        text = listing(data)
        assert "private_input" not in text and "external" not in text, (at, text)
    for options in (dict(second="Wpublic_two"), dict(second="tpublic_two"),
                    dict(extra=[(0x230, "Talso_public")]), dict(extra=[(0x220, "talias")]),
                    dict(extra=[(0x250, "tlocal_hook")]), dict(duplicate=True),
                    dict(conflict=True), dict(public_type=11, local_type=7),
                    *(dict(local_type=i) for i in (0, 6, 7, 8))):
        text = listing(kcfi_definitions(**options))
        assert "private_input" not in text and "external" not in text, (options, text)
    for at, word in ((0x21C, NOP), (0x22C, NOP), (0x218, NOP), (0x718, 0xD63F0140),
                     (0x224, 0x34000041)):  # cbz w1 contradicts the one-argument ABI
        data = kcfi_definitions()
        struct.pack_into("<I", data, at, word)
        text = listing(data)
        assert "private_input" not in text and "external" not in text, (at, text)


def receiver_image(*, before=False, weak=False, alias=False, duplicate=False,
                   different=False, global_btf=False, setup=None, replacement=False,
                   call_pad=0, no_call=False, unclosed=False, bad_entry=False,
                   saved=False, weak_helper=False, late_trap=False, joined=False, edit=None,
                   position=0, shifted=False, shared_name=False):
    """The private routine has no type word and does not use its last input."""
    strings = bytearray(b"\0")

    def name(text):
        at = len(strings)
        strings.extend(text.encode() + b"\0")
        return at

    records = bytearray(struct.pack("<4I", name("int"), 1 << 24, 4, 0x01000020))
    for spelling in ("receiver", "other"):
        records.extend(struct.pack("<6I", name(spelling), 4 << 24 | 1, 8,
                                   name("member"), 1, 0))
    for kind, ref in ((2, 2), (2, 3), (10, 2), (2, 6)):
        records.extend(struct.pack("<3I", 0, kind << 24, ref))
    def prototype(args):
        records.extend(struct.pack("<3I", 0, 13 << 24 | len(args), 1))
        for label, ref in args:
            offset = name(label) if isinstance(label, str) else label
            records.extend(struct.pack("<2I", offset, ref))

    prefix = [(f"index{i}", 1) for i in range(position)]
    owner = name("owner") if shared_name else None
    prototype([*prefix, (owner or "source", 4)])
    local = [*prefix, (owner or "owner", 5 if different else 7)]
    if shifted:
        local[0], local[-1] = local[-1], local[0]
    if len(local) < 8:
        local.append(("options", 1))
    prototype(local)
    records.extend(struct.pack("<3I", name("public_reader"), 12 << 24 | 1, 8))
    for _ in range(1 + duplicate):
        records.extend(struct.pack("<3I", name("read_member"), 12 << 24 | global_btf, 9))
    if saved:
        records.extend(struct.pack("<3I", name("test_owner"), 12 << 24 | 1, 8))
    table = (struct.pack("<HBBIIIII", 0xEB9F, 1, 0, 24, 0, len(records), len(records),
                         len(strings)) + records + strings)
    btf = 0x800
    caller, callee = (0x260 if before or saved else 0x200), 0x220
    destination = 0 if shifted else position
    if saved:
        # Save the receiver in x19, call a public routine and restore
        # the same argument after two paths meet.
        words = [BTI, PUSH_LR, 0xA9BF53F3, 0xAA0003F3 | position << 16,
                 branch(caller + 16, 0x300) | 0x80000000,
                 0x34000040, NOP, 0xAA1303E0 | destination,
                 0x52800020 | (position if shifted else int(not position)),
                 branch(caller + 36, callee) | 0x80000000, 0xA8C153F3, POP_LR, RET]
        if late_trap:
            # The first local call receives the saved pointer. The second
            # does not. Its prefix crosses a trap on a separate path.
            words[5:9] = [0xAA1303E0, branch(caller + 24, callee) | 0x80000000,
                          0x34000040, 0xD42AA240]
        if joined:
            # One arm keeps x0. The other changes it and copies back the
            # original x19 value before the paths join.
            words[4:8] = [0x34000060, 0xAA0103E0, 0xAA1303E0, NOP]
        if edit:
            words[edit[0]] = edit[1]
    else:
        if setup is None:
            setup = 0x52800020 if position else 0x52800021
        words = [BTI, PUSH_LR, setup]
        if shifted:
            words.append(0x52800020 | position)
        call = branch(caller + len(words) * 4, callee + call_pad) | 0x80000000
        words += [NOP if no_call else call, POP_LR, RET]
    symbols = [(caller, ("W" if weak else "T") + "public_reader"),
               (caller + 4 * len(words), "tend_reader"), (callee, "tread_member"),
               (callee + 12, "tend_member"), (btf, "D__start_rodata"),
               (btf, "R__start_BTF"), (btf + len(table), "R__stop_BTF"),
               (btf + len(table), "D__end_rodata")]
    if alias:
        symbols.append((callee, "tsecond_label"))
    if saved:
        symbols += [(0x300, ("W" if weak_helper else "T") + "test_owner"),
                    (0x30C, "tend_test")]
    data = make_image(0x1000, version="5.15.0", extra_symbols=symbols, modern_kallsyms=True)
    data[btf:btf + len(table)] = table
    struct.pack_into(f"<{len(words) + 2}I", data, caller, *words, BTI, RET)
    load = 0xB9400000 | position << 5
    if saved:
        struct.pack_into("<5I", data, 0x300, BTI, load, RET, BTI, RET)
    member = 0xB9400000 | destination << 5
    struct.pack_into("<5I", data, callee, BTI, 0x34000042 if bad_entry else member,
                     NOP if unclosed else RET, BTI, RET)
    if replacement:
        rec = 0x1000 + TABLE_OFFSET
        struct.pack_into("<iiHBB", data, rec, caller + 8 - rec, 0x240 - rec - 4, 17, 4, 4)
        struct.pack_into("<I", data, 0x240, 0xAA0103E0)
    return data


def check_receiver_call(neverd, folder):
    path, output = folder / "kernel", folder / "receiver.c"

    def check_signature(text, position=0, shifted=False):
        signature = re.search(r"\bint32_t read_member\(([^)]*)\)", text)
        assert signature, text
        args = [f"int32_t index{i}" for i in range(position)] + ["void *owner"]
        if shifted:
            args[0], args[-1] = args[-1], args[0]
        if len(args) < 8:
            args.append("int32_t options")
        # Fast keeps the register spelling and annotates it with the BTF
        # name. Check that the annotation belongs to this argument.
        actual = signature[1].split(",")
        assert len(actual) == len(args), text
        for i, (param, expected) in enumerate(zip(actual, args)):
            param = re.sub(rf"\bx{i}\s*/\*\s*(\w+)\s*\*/", r"\1", param)
            assert re.sub(r"\s*\*\s*", " *", param.strip()) == expected, text

    def listing(mode, **options):
        path.write_bytes(receiver_image(**options))
        subprocess.run([neverd, mode, str(path), "--loader=binary", "--processor=aarch64",
                        "--load-base=0x540000", "--no-debug", "--func=0x540220",
                        "-o", str(output)], check=True)
        return output.read_text()

    for mode in ("decompile", "fast-decompile"):
        for options in ({}, dict(before=True), dict(setup=0xB4000040),
                        dict(saved=True), dict(saved=True, joined=True),
                        dict(saved=True, late_trap=True)):
            text = listing(mode, **options)
            check_signature(text)
    for key in ("weak", "alias", "duplicate", "different", "global_btf", "replacement",
                "no_call", "unclosed", "bad_entry"):
        text = listing("fast-decompile", **{key: True})
        assert "options" not in text, (key, text)
    # Changing x0 or w0, a backward edge, or calling into the body
    # cannot establish transfer of the public receiver.
    for options in (dict(setup=0xAA0103E0), dict(setup=0x52800020),
                    dict(setup=0xB5FFFFE0), dict(call_pad=4)):
        text = listing("fast-decompile", **options)
        assert "options" not in text, (options, text)
    # A W-register write on just one path, an edge bypassing the
    # restore or a loop back into it prevents a must-reach proof.
    for options in (dict(weak_helper=True), dict(replacement=True),
                    dict(late_trap=True, edit=(5, 0x2A1303E0)),
                    dict(joined=True, edit=(6, NOP)),
                    dict(joined=True, edit=(6, 0xAA1403E0)),
                    dict(edit=(3, 0x2A0003F3)), dict(edit=(6, 0x52800033)),
                    dict(edit=(5, 0x34000060)), dict(edit=(8, 0x52800020)),
                    dict(edit=(6, 0x35FFFFE0))):
        text = listing("fast-decompile", saved=True, **options)
        assert "options" not in text, (options, text)

    # Independent copies can travel in a nonzero argument register. A
    # matching layout elsewhere in the list is insufficient.
    for mode in ("decompile", "fast-decompile"):
        for position in (1, 7):
            for saved in (False, True):
                text = listing(mode, position=position, saved=saved)
                check_signature(text, position)
    for position in (1, 7):
        for options in (dict(different=True), dict(shifted=True),
                        dict(setup=0x52800020 | position), dict(setup=0xAA0003E0 | position),
                        dict(saved=True, edit=(7, 0x2A1303E0 | position)),
                        dict(saved=True, edit=(7, 0xAA1303E0)),
                        dict(saved=True, edit=(3, 0xAA0003F3))):
            text = listing("fast-decompile", position=position, **options)
            assert "owner" not in text, (position, options, text)

    # Keep one named pointer live across a change of argument position.
    # A different name, W copy, clobbered predecessor or unknown call
    # prevents this proof even if the two structural types agree.
    for position in (1, 7):
        move = 0xAA0003E0 | position << 16
        source = dict(shifted=True, shared_name=True, position=position, setup=move)
        for mode in ("decompile", "fast-decompile"):
            for saved in (False, True):
                text = listing(mode, **source, saved=saved)
                check_signature(text, position, shifted=True)
        for change in (dict(shared_name=False), dict(different=True),
                       dict(setup=move & 0x7FFFFFFF), dict(setup=0xAA0003E0),
                       dict(saved=True, weak_helper=True), dict(replacement=True),
                       dict(saved=True, edit=(5, 0x34000060)),
                       dict(saved=True, edit=(6, 0x52800033)),
                       dict(saved=True, edit=(7, 0x2A1303E0)),
                       dict(saved=True, edit=(8, 0x52800020))):
            text = listing("fast-decompile", **(source | change))
            assert "owner" not in text, (position, change, text)


def check_kernel_entry_prototypes(neverd, folder):
    path, output = folder / "kernel", folder / "entries.c"
    symbols = [(0x200, "T__do_softirq"), (0x200, "T__irqentry_text_end"),
               (0x200, "T__softirqentry_text_start"), (0x210, "T__softirqentry_text_end"),
               (0x220, "T_printk"), (0x240, "Tlog_caller"), (0x260, "Tnext_entry")]
    data = make_image(0x1000, version="5.15.100-android13-7",
                      modern_kallsyms=True, extra_symbols=symbols)
    # Writing a scratch value to w0 does not turn the softirq dispatcher
    # into an integer function, even at a shared linker boundary.
    for at in (0x200, 0x220):
        struct.pack_into("<3I", data, at, BTI, 0x528000E0, RET)
    # mov w0, #1; mov w1, #42; bl _printk; ret
    struct.pack_into("<5I", data, 0x240, BTI, 0x52800020, 0x52800541,
                     branch(0x24C, 0x220) | 0x80000000, RET)
    path.write_bytes(data)

    def listing(mode, entry):
        subprocess.run([neverd, mode, str(path), "--loader=binary", "--processor=aarch64",
                        "--load-base=0x540000", "--no-debug", f"--func={0x540000 + entry:#x}",
                        "-o", str(output)], check=True)
        return output.read_text()

    for mode in ("decompile", "fast-decompile"):
        text = listing(mode, 0x200)
        assert re.search(r"\bvoid __do_softirq\((?:void)?\)", text), text
    text = listing("fast-decompile", 0x220)
    assert re.search(r"\bint32_t _printk\(void\s*\*[^,]+, \.\.\.\)", text), text
    text = listing("fast-decompile", 0x240)
    assert re.search(r"_printk\([^,]+, (?:42|0x2a)\)", text), text


def write_cfi_check(data, step, first, public, check, fail):
    # adrp/add x8,group; sub x8,x1,x8; ror x8,x8,#log2(step);
    # cmp x8,#3; b.lo success; b failure. The fourth slot is outside.
    auth = step == 8 and not public
    e = [AUTIASP] if auth else []
    failure = check + 32 + 4 * auth
    words = [0x90000008, 0x91000108 | first << 10, 0xCB080028,
             0x93C80D08 if step == 8 else 0x93C80908, 0xF1000D1F,
             0x54000043, branch(check + 24, failure), *e, RET]
    if public:
        words += [PACIASP, 0xF81F0FFE, 0xAA0203E0,
                  0x80000000 | branch(failure + 12, fail),
                  0xF84107FE, AUTIASP, RET]
    else:
        words += [0xAA0203E0, *e, branch(failure + 4 + 4 * auth, fail)]
    if auth:
        struct.pack_into("<I", data, check - 4, PACIASP)
    struct.pack_into(f"<{len(words)}I", data, check, *words)
    struct.pack_into("<I", data, fail, RET)
    return data


def unlabelled_cfi_group(step, second="Tpm_generic_resume", extra=(),
                         version="5.10.209-android12-9-fixture", *, first="Tpm_generic_suspend",
                         banner_offset=BANNER_OFFSET, third="tlocal_callback"):
    check, fail, jt = 0x400, 0x450, 0x600
    names = (first, second, third, "Toutside_group")
    symbols = [(check, "T__cfi_check"), (fail, "t__cfi_check_fail"),
               (jt, "T__cfi_jt_start"), (jt + 5 * step, "T__cfi_jt_end")]
    for i, name in enumerate(names):
        symbols.append((0x200 + 32 * i, name))
        symbols.append((jt + step * (i + 1), "t" + name[1:] + ".cfi_jt"))
    data = make_image(0x1000, version=version, modern_kallsyms=True,
                      extra_symbols=symbols + list(extra), banner_offset=banner_offset)
    for i in range(len(names)):
        at, site = 0x200 + 32 * i, jt + step * (i + 1)
        struct.pack_into("<3I", data, at, BTI, 0x528000E0, RET)
        if step == 8:
            struct.pack_into("<I", data, site, BTI)
            site += 4
        struct.pack_into("<I", data, site, branch(site, at))
    return write_cfi_check(data, step, jt + step, True, check, fail)


def cfi_alternative_owner(step, *, offset=8, binding="T", alias=False, changed=False):
    extras = [(0x240, "Tcallback_alias")] if alias else ()
    data = unlabelled_cfi_group(step, third=binding + "handle_event", extra=extras)
    # A branch selects one of two constant results. A patch at the second
    # instruction can instead change the test of an incoming register.
    struct.pack_into("<5I", data, 0x240, BTI, 0x528000E0, NOP, 0x52800100, RET)
    record = 0x1000 + TABLE_OFFSET
    replacement = 0x1000 + REPLACEMENT_OFFSET
    site = 0x240 + offset
    struct.pack_into("<iiHBB", data, record, site - record,
                     replacement - record - 4, 37, 4, 4)
    word = 0xB4000042 if offset == 4 else branch(site, site + 8)
    struct.pack_into("<I", data, replacement, word)
    if changed:
        struct.pack_into("<I", data, 0x400 + 20, NOP)
    return data


def btf_cfi_group(step, *, conflicting=False, second="Tpublic_two", extra=()):
    btf = 0x800
    strings = b"\0int\0context\0public_one\0public_two\0"
    records = (struct.pack("<4I", 1, 1 << 24, 4, 0x01000020) +
               struct.pack("<6I", 0, 2 << 24, 0, 0, 2 << 24, 1) +  # void *, int *
               struct.pack("<5I", 0, 13 << 24 | 1, 1, 5, 2) +
               struct.pack("<5I", 0, 13 << 24 | 1, 1, 5, 3 if conflicting else 2) +
               struct.pack("<6I", 13, 12 << 24, 4, 24, 12 << 24, 5))
    table = (struct.pack("<HBBIIIII", 0xEB9F, 1, 0, 24, 0, len(records), len(records),
                         len(strings)) + records + strings)
    symbols = [(btf, "D__start_rodata"), (btf, "R__start_BTF"),
               (btf + len(table), "R__stop_BTF"), (btf + len(table), "D__end_rodata")]
    data = unlabelled_cfi_group(step, second, symbols + list(extra),
                                "5.10.209-android13-1", first="Tpublic_one")
    data[btf:btf + len(table)] = table
    return data


def scalar_btf(records):
    strings = bytearray(b"\0")
    data = bytearray()
    for record in records:
        for field in record:
            if isinstance(field, str):
                offset = len(strings)
                strings.extend(field.encode() + b"\0")
                field = offset
            data.extend(struct.pack("<I", field))
    return (struct.pack("<HBBIIIII", 0xEB9F, 1, 0, 24, 0, len(data), len(data),
                        len(strings)) + data + strings)


def private_cfi_group(step, *, encoding=None, result=None, conflict=False, extra=(),
                      duplicate=False, repeated=False, different=False, public=0):
    records = [("int", 1 << 24, 4, 0x01000020),
               (0, 2 << 24, 0), (0, 2 << 24, 1),  # void *, int *
               (result or "result", 6 << 24 | 1, 4, "ok", 1)]
    for i, arg in enumerate(("first", "second", "owner")):
        proto = [0, 13 << 24 | (1 + repeated), 4 if result else 1,
                 arg, 3 if conflict and i == 1 else 2]
        if repeated:
            proto.extend(["right", 3 if different else 2])
        records.append(proto)
    for i, text in enumerate(("worker_a", "worker_b", "local_callback")):
        records.append((text, 12 << 24, 5 + i))
    if duplicate:
        records.append(("worker_b", 12 << 24, 6))
    table, btf = scalar_btf(records), 0x800
    symbols = [(btf, "D__start_rodata"), (btf, "R__start_BTF"),
               (btf + len(table), "R__stop_BTF"), (btf + len(table), "D__end_rodata")]
    if public < 2:
        symbols.append((0x220, "tworker_b." + "0123456789abcdef" * 2))
    if encoding is not None:
        symbols.append((0x600 + step, f"t__typeid__ZTSF{encoding}E_global_addr"))
    first = "Tworker_a" if public else "tworker_a"
    second = "Tworker_b" if public > 1 else "tworker_b"
    data = unlabelled_cfi_group(step, second, symbols + list(extra),
                                "5.10.209-android13-1", first=first)
    data[btf:btf + len(table)] = table
    for at in (0x200, 0x220, 0x240):
        struct.pack_into("<8I", data, at, BTI, *([NOP] * 5), 0x528000E0, RET)
    return data


def shared_cfi_test(step, *, backward=False, change=None, conflict=False):
    # Address materialization and the common range test can be in
    # different basic blocks. The only connecting instruction is B.
    image = private_cfi_group(step, conflict=conflict)
    if backward:
        image[0x43C:0x444] = image[0x400:0x408]
        struct.pack_into("<2I", image, 0x400, branch(0x400, 0x43C), NOP)
        struct.pack_into("<I", image, 0x444, branch(0x444, 0x408))
    else:
        image[0x418:0x44C] = image[0x408:0x43C]
        struct.pack_into("<4I", image, 0x408, branch(0x408, 0x418), NOP, NOP, NOP)
        struct.pack_into("<I", image, 0x43C, branch(0x43C, 0x450) | 0x80000000)
    if change:
        struct.pack_into("<I", image, *change)
    return image


def single_cfi_test(step, *, shared=False, encoding="iPv", change=None, patched=None, extra=()):
    image = private_cfi_group(step, encoding=encoding, extra=extra)
    # cmp x1, x8; b.ne failure. Only one address can succeed.
    check, test, failure = 0x400, 0x418 if shared else 0x408, 0x430
    image[0x408:0x450] = bytes(0x48)
    if shared:
        struct.pack_into("<I", image, check + 8, branch(check + 8, test))
    cond = 0x54000001 | ((failure - test - 4) // 4 << 5)
    struct.pack_into("<3I", image, test, 0xEB08003F, cond, RET)
    struct.pack_into("<2I", image, failure, 0xAA0203E0, branch(failure + 4, 0x450))
    if change:
        struct.pack_into("<I", image, *change)
    if patched is not None:
        record, storage = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
        struct.pack_into("<iiHBB", image, record, patched - record, storage - record - 4,
                         37, 4, 4)
        struct.pack_into("<I", image, storage, NOP)
    return image


def context_callback_image(*, param="discard", change=None, patch=None,
                           storage=0xD53CD049, helper="Treset_value"):
    table = scalar_btf([("int", 1 << 24, 4, 0x01000020), (0, 2 << 24, 0),
                        (0, 13 << 24, 1), (0, 13 << 24 | 1, 0, param, 2),
                        ("run_callback", 12 << 24 | 1, 3),
                        ("do_update", 12 << 24 | 1, 4)])
    btf = 0x800
    symbols = [(0x240, "Trun_callback"), (0x25C, "Tstart_task"),
               (0x260, "Tdo_update"), (0x27C, "Tnext_job"),
               (0x300, helper), (0x30C, "Tnext_child"),
               (btf, "D__start_rodata"), (btf, "R__start_BTF"),
               (btf + len(table), "R__stop_BTF"), (btf + len(table), "D__end_rodata")]
    data = make_image(0x1000, modern_kallsyms=True, extra_symbols=symbols)
    data[btf:btf + len(table)] = table
    # BL do_update with x0 untouched, then return zero independently.
    struct.pack_into("<7I", data, 0x240, BTI, PUSH_LR, NOP,
                     branch(0x24C, 0x260) | 0x80000000, 0x2A1F03E0, POP_LR, RET)
    # mrs x9, TPIDR_EL1; cbz x9, return; bl reset_value
    struct.pack_into("<7I", data, 0x260, BTI, PUSH_LR, 0xD538D089, 0xB4000049,
                     branch(0x270, 0x300) | 0x80000000, POP_LR, RET)
    struct.pack_into("<3I", data, 0x300, BTI, 0xD2800040, RET)
    for end in (0x25C, 0x27C, 0x30C):
        struct.pack_into("<I", data, end, BTI)
        if end != 0x25C:
            struct.pack_into("<I", data, end + 4, RET)
    if change:
        struct.pack_into("<I", data, *change)
    if patch is not None:
        record, code = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
        struct.pack_into("<iiHBB", data, record, patch - record, code - record - 4, 37, 4, 4)
        struct.pack_into("<I", data, code, storage)
    return data


def local_void_image(*, result=0, duplicate=False, extra=(), patched=False, change=None,
                     distant=False):
    # mrs x9, tpidr_el1; cbz x9, done; mov x0, #1; done: ret
    body = [BTI, 0xD538D089, 0xB4000049, 0xD2800020, RET]
    if distant:
        # Both tests reach the distant epilogue. Only the first edge
        # carries the incoming X0. The long path kills every input early.
        body = [BTI, 0xD538D089, 0xB40006C9, 0xD2800020, 0x36000689]
        body += [0xD2800020 | reg for reg in range(1, 9)]
        body += [NOP] * (56 - len(body)) + [NOP, RET]
    if change:
        body[change[0]] = change[1]
    func = ("work_done", 12 << 24, 2)
    records = [("int", 1 << 24, 4, 0x01000020), (0, 13 << 24, result), func]
    if duplicate:
        records.append(func)
    table = scalar_btf(records)
    entry, btf = 0x240, 0x800
    after = entry + 4 * len(body)
    symbols = [(entry, "twork_done"), (after, "Tnext_task"),
               (btf, "D__start_rodata"), (btf, "R__start_BTF"),
               (btf + len(table), "R__stop_BTF"), (btf + len(table), "D__end_rodata")]
    data = make_image(0x1000, modern_kallsyms=True, extra_symbols=symbols + list(extra))
    data[btf:btf + len(table)] = table
    struct.pack_into(f"<{len(body)}I", data, entry, *body)
    struct.pack_into("<2I", data, after, BTI, RET)
    if patched:
        record, storage = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
        struct.pack_into("<iiHBB", data, record, entry + 4 - record, storage - record - 4,
                         37, 4, 4)
        struct.pack_into("<I", data, storage, add_w0(2))
    return data


def local_exit_image(*, address=0x300, public_result=1, extra=(), change=None, second=False,
                     record=False, different=False, padding=0, field=False):
    local = [0, 13 << 24 | (1 + second), 1, "item", 3]
    if second:
        local.extend(["spare", 1])
    records = [("int", 1 << 24, 4, 0x01000020), ("unsigned", 1 << 24, 4, 32),
               (0, 2 << 24, 8 if record else 1), local,
               (0, 13 << 24 | 1, public_result, "item", 10 if different else 3),
               ("read_item", 12 << 24, 4), ("use_item", 12 << 24 | 1, 5)]
    if record:
        records.append(("node", 4 << 24 | 1, 12, "value", 1, 64)
                       if field else ("node", 4 << 24, 4))
    if different:
        records.extend([("other", 4 << 24, 4), (0, 2 << 24, 9)])
    table = scalar_btf(records)
    btf = 0x800
    after = 0x260 + padding * 4
    symbols = [(0x240, "tread_item"), (after, "Tafter_read"), (address, "Tuse_item"),
               (btf, "D__start_rodata"), (btf, "R__start_BTF"),
               (btf + len(table), "R__stop_BTF"), (btf + len(table), "D__end_rodata")]
    data = make_image(0x1000, modern_kallsyms=True, extra_symbols=symbols + list(extra))
    data[btf:btf + len(table)] = table
    struct.pack_into("<2I", data, after, BTI, RET)
    struct.pack_into("<2I", data, address, 0xB9400000, RET)
    # add x0, x0, #4; bl use_item; restore the frame and return x0.
    words = ([BTI, PUSH_LR, 0x91001000, NOP] + [NOP] * padding +
             [branch(after - 16, address) | 0x80000000, POP_LR, 0xD50323BF, RET])
    if change:
        words[change[0]] = change[1]
    struct.pack_into(f"<{len(words)}I", data, 0x240, *words)
    return data


def local_void_exits_image(*, path="shared", change=None, result=0, other=0, extra=(),
                           target="Tput_item", local="tfinish_item", spare=False, patch=None):
    proto = [0, 13 << 24 | (1 + spare), result, "item", 2]
    if spare:
        proto.extend(["spare", 1])
    table = scalar_btf([("int", 1 << 24, 4, 0x01000020), (0, 2 << 24, 1), proto,
                        (0, 13 << 24 | 1, 0, "dest", 2),
                        (0, 13 << 24 | 1, other, "source", 2),
                        ("finish_item", 12 << 24, 3), ("use_item", 12 << 24 | 1, 4),
                        ("put_item", 12 << 24 | 1, 5)])
    btf = 0x800
    symbols = [(0x240, local), (0x268, "Tafter_finish"), (0x300, "Tuse_item"),
               (0x320, target), (btf, "D__start_rodata"), (btf, "R__start_BTF"),
               (btf + len(table), "R__stop_BTF"), (btf + len(table), "D__end_rodata")]
    data = make_image(0x1000, modern_kallsyms=True, extra_symbols=symbols + list(extra))
    data[btf:btf + len(table)] = table
    for site in (0x268, 0x300, 0x320):
        struct.pack_into("<2I", data, site, BTI, RET)

    def call(pc, to=0x320):
        return branch(pc, to) | 0x80000000

    # add x0, x0, #4 / cbz x0, second / bl use_item
    second, tail = {
        "separate": (0x25C, [POP_LR, RET, call(0x25C), POP_LR, RET]),
        "backward": (0x260, [branch(0x254, 0x258), POP_LR, RET, call(0x260),
                             branch(0x264, 0x258)]),
        "shared": (0x258, [branch(0x254, 0x260), call(0x258), branch(0x25C, 0x260),
                           POP_LR, RET]),
        "single": (0x258, [branch(0x254, 0x260), NOP, NOP, POP_LR, RET]),
    }[path]
    words = [BTI, PUSH_LR, 0x91001000, 0xB4000000 | (second - 0x24C) << 3,
             call(0x250, 0x300), *tail]
    if change:
        words[change[0]] = change[1]
    struct.pack_into("<10I", data, 0x240, *words)
    if patch:
        rec, alt = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
        struct.pack_into("<iiHBB", data, rec, patch - rec, alt - rec - 4, 37, 4, 4)
        struct.pack_into("<I", data, alt, add_w0(2))
    return data


def named_cfi_local(encoding="iPi", **options):
    jt, slot = 0x600, 0x608
    symbols = [(0x400, "T__cfi_check"), (0x450, "t__cfi_check_fail"),
               (jt, "T__cfi_jt_start"), (slot, "tread_item.cfi_jt"),
               (slot, f"t__typeid__ZTSF{encoding}E_global_addr"),
               (slot + 8, "T__cfi_jt_end")]
    data = local_exit_image(extra=symbols, **options)
    struct.pack_into("<2I", data, slot, BTI, branch(slot + 4, 0x240))
    struct.pack_into("<7I", data, 0x400, 0x90000008, 0x91000108 | slot << 10,
                     0xEB08003F, 0x54000041, RET, 0xAA0203E0, branch(0x418, 0x450))
    struct.pack_into("<I", data, 0x450, RET)
    return data


def local_record_call_image(*, second=False, change=None, patched=False, **options):
    """A private caller passes a record and computes its own return value."""
    data = local_exit_image(record=True, second=second, padding=4, **options)
    words = [BTI, PUSH_LR, 0xA9BF53F3, NOP, NOP, NOP, NOP,
             branch(0x25C, 0x300) | 0x80000000,
             0x11000400, 0xA8C153F3, POP_LR, RET]
    if second:
        # mov x19, x0 / cbz w1, join / nop / join: mov x0, x19
        words[3:7] = [0xAA0003F3, 0x34000041, NOP, 0xAA1303E0]
    if change:
        words[change[0]] = change[1]
    struct.pack_into(f"<{len(words)}I", data, 0x240, *words)
    if patched:
        record, replacement = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
        struct.pack_into("<iiHBB", data, record, 0x258 - record,
                         replacement - record - 4, 37, 4, 4)
        struct.pack_into("<I", data, replacement, 0x2A1F03E0)
    return data


def adjacent_local_image(*, call="left", extra=(), reverse=False,
                         missing=False, external=False, between=False,
                         second=False, change=None, patch=None,
                         right="Tlast_step", local="tadjust_count", skip=False,
                         left="Tfirst_step", other=None):
    # The local has no record argument and returns its own arithmetic.
    # Check three consecutive definitions, two global anchors, a call
    # from one of those anchors and the local's live input registers.
    entries = [(0x220, left), (0x234, local), (0x240, right),
               (0x254, other or "Tafter_step")]
    if other:
        entries.append((0x268, "Tafter_caller"))
    param = [0, 13 << 24 | (1 + second), 1, "amount", 1]
    if second:
        param.extend(["spare", 1])
    records = [("int", 1 << 24, 4, 0x01000020),
               (0, 13 << 24 | 1, 1, "input", 1),
               ("first_step", 12 << 24 | 1, 2)]
    if between:
        records.append(("unrelated", 12 << 24, 2))
    records.extend([param, ("adjust_count", 12 << 24 | (2 if external else 0),
                            len(records) + 1)])
    if not missing:
        records.append(("last_step", 12 << 24 | 1, 2))
    if reverse:
        records[2], records[-1] = records[-1], records[2]
    if other:
        records.append(("after_step", 12 << 24 | 1, 2))
    table, btf = scalar_btf(records), 0x800
    symbols = entries + list(extra) + [
        (btf, "D__start_rodata"), (btf, "R__start_BTF"),
        (btf + len(table), "R__stop_BTF"), (btf + len(table), "D__end_rodata")]
    data = make_image(0x1000, modern_kallsyms=True, extra_symbols=symbols)
    data[btf:btf + len(table)] = table
    for addr, side in ((0x220, "left"), (0x240, "right")):
        bl = (branch(addr + 8, 0x234) | 0x80000000) if call == side else NOP
        struct.pack_into("<5I", data, addr, BTI, PUSH_LR, bl, POP_LR, RET)
    if skip:
        struct.pack_into("<I", data, 0x224, branch(0x224, 0x230))
    struct.pack_into("<3I", data, 0x234, BTI, 0x11001C00 if change is None else change, RET)
    if other:
        bl = branch(0x25C, 0x234) | 0x80000000
        struct.pack_into("<7I", data, 0x254, BTI, PUSH_LR, bl, POP_LR, RET, BTI, RET)
    else:
        struct.pack_into("<2I", data, 0x254, BTI, RET)
    if patch is not None:
        record, replacement = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
        struct.pack_into("<iiHBB", data, record, patch - record,
                         replacement - record - 4, 37, 4, 4)
        struct.pack_into("<I", data, replacement, NOP)
    return data


def local_member_image(*, edit=None, field=8, second=False, alias=False,
                       duplicate=False, aggregate=False, bitfield=False, patch=None,
                       copied=False, guarded=False, pair=False, store=False, nested=False,
                       after_system=None):
    # A static name alone does not associate this prototype with the
    # address. Check the incoming register and the complete storage unit.
    proto = [0, 13 << 24 | (1 + second), 1, "item", 3]
    if second:
        proto.extend(["amount", 1])
    records = [("int", 1 << 24, 4, 0x01000020),
               ("node", 4 << 24 | 2 | (int(bitfield) << 31), 80,
                "header", 1, 0, 0 if aggregate else "value", 7 if aggregate else 1,
                field * 8 | (24 << 24 if bitfield else 0)),
               (0, 2 << 24, 2), proto, ("read_item", 12 << 24, 4)]
    if guarded or pair or store:
        name, kind, *layout = records[1]
        records[1] = (name, kind + 1, *layout, "total", 1, (16 if guarded else 12) * 8)
    if nested:
        records[1] = ("node", 4 << 24 | 2, 80, "header", 1, 0, "info", 6, 4 * 8)
        records.append(("detail", 4 << 24 | 1, 12, "value", 1, (field - 4) * 8))
    if aggregate:
        records.extend([("unsigned long", 1 << 24, 8, 64),
                        (0, 5 << 24 | 2, 8, "old", 6, 0, "new", 6, 0)])
    if duplicate:
        records.append(("read_item", 12 << 24, 4))
    table, btf = scalar_btf(records), 0x800
    words = [BTI, NOP, 0xF9400408 if aggregate else 0xB9400808, 0x2A0803E0, RET]
    if after_system is not None:
        # LDR W8, [X0, #8] / MRS X8, TPIDR_EL1 / BL / B / restore / RET
        words = [BTI, PUSH_LR, 0xB9400808, 0xD538D088, branch(0x250, 0x260) | 0x80000000,
                 branch(0x254, 0x258), after_system, RET]
    elif store:
        # Write both fields with stp w8, w10, [x0, #8].
        words = [BTI, 0x52800028, 0x5280004A, 0x29012808, 0x2A0803E0, RET]
    elif pair:
        # ldp w8, w10, [x0, #8] / add w0, w8, w10
        words = [BTI, NOP, 0x29412808, 0x0B0A0100, RET]
    elif guarded:
        # mov x9, x0 / cbz x9, ret / two distinct fields / add w0, w8, w10
        words = [BTI, 0xAA0003E9, 0xB4000089, 0xB9400928, 0xB940112A, 0x0B0A0100, RET]
    elif copied:
        # X9 must survive the write to X0. A W9 copy would truncate the pointer.
        words = [BTI, 0xAA0003E9, 0xAA1F03E0, 0xB9400928, 0x2A0803E0, RET]
    elif patch is not None:
        # The load and CBZ must be stable. The last MOV can change
        # without affecting the field already read through incoming X0.
        words = [BTI, 0xB9400808, 0x34000048, 0x2A0803E0, RET]
    if edit:
        words[edit[0]] = edit[1]
    end = 0x240 + len(words) * 4
    symbols = [(0x240, "tread_item"), (end, "Tafter_read"),
               (btf, "D__start_rodata"), (btf, "R__start_BTF"),
               (btf + len(table), "R__stop_BTF"), (btf + len(table), "D__end_rodata")]
    if alias:
        symbols.append((0x240, "tother"))
    data = make_image(0x1000, modern_kallsyms=True, extra_symbols=symbols)
    data[btf:btf + len(table)] = table
    struct.pack_into(f"<{len(words) + 2}I", data, 0x240, *words, BTI, RET)
    if patch is not None:
        record, replacement = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
        struct.pack_into("<iiHBB", data, record, 0x240 + 4 * patch - record,
                         replacement - record - 4, 37, 4, 4)
        struct.pack_into("<I", data, replacement, 0x2A1F03E0)
    return data


def local_link_image(name="__list_del_entry", *, reg=8, edit=None, field=64, tag="list_head",
                     checker=None, result=0, duplicate=False, linkage=0, patched=False,
                     reversed_arms=False, skipped=False, pointer=2):
    remove = name == "__list_del_entry"
    args = ("node",) if remove else (("node", "prev", "next") if name == "__list_add"
                                    else ("node", "head"))
    proto = [0, 13 << 24 | len(args), result]
    for param in args:
        proto.extend([param, pointer])
    records = [(tag, 4 << 24 | 2, 16, "next", 2, 0, "prev", 2, field),
               (0, 2 << 24, 1), proto, (name, 12 << 24 | linkage, 3), (0, 2 << 24, 0)]
    if duplicate:
        records.append(records[0])
    table, btf = scalar_btf(records), 0x800

    def load(dest, base, back=False):
        return 0xF9400000 | (int(back) << 10) | base << 5 | dest

    def cmp(left, right):
        return 0xEB00001F | left << 5 | right << 16

    entry, report, caller = 0x210, 0x500, 0x380
    if remove:
        prev, after, tmp = reg, reg + 1, reg + 2
        checks = [load(prev, 0, True), load(tmp, prev), cmp(tmp, 0), "ne",
                  load(after, 0), load(tmp, after, True), cmp(tmp, 0), "ne"]
        stores = [0xF9000400 | after << 5 | prev, 0xF9000000 | prev << 5 | after]
    else:
        checks = [load(reg, 2, True), cmp(reg, 1), "ne", cmp(0, 1), "eq",
                  cmp(0, 2), "eq", load(reg, 1), cmp(reg, 2), "ne"]
        if name == "list_add":
            # A chain of two CCMPs propagates failure through Z.
            checks = [load(2, 1), load(reg, 2, True), cmp(reg, 1),
                      0xFA410004, 0xFA401044, "eq"]
        if name == "list_add_tail":
            checks = [0xAA0103E2, load(1, 1, True), *checks[3:]]
        stores = [0xF9000440, 0xA9000402, 0xF9000020]
    success = [*stores, RET]
    failure = len(checks) + (0 if reversed_arms else len(success))
    call = entry + 4 * (failure + 3)
    slow = [PACIASP, PUSH_LR, 0x910003FD, branch(call, report) | 0x80000000,
            POP_LR, AUTIASP, RET]
    for i, cond in enumerate(checks):
        if isinstance(cond, str):
            invert = reversed_arms and i + 1 == len(checks)
            dest = failure + (len(slow) if invert else 0)
            checks[i] = 0x54000000 | (dest - i) << 5 | ((cond == "ne") ^ invert)
    words = checks + (slow + success if reversed_arms else success + slow)
    if edit:
        words[edit[0]] = edit[1]
    end = entry + len(words) * 4
    helper = checker or ("__list_del_entry_valid_or_report" if remove
                         else "__list_add_valid_or_report")
    symbols = [(entry, "t" + name), (0x2A0, "t" + name), (end, "tend_list"),
               (caller, "tlocal_caller"), (caller + 12, "tnext_local"),
               (report, "T" + helper), (report + 8, "Tafter_check"),
               (btf, "D__start_rodata"), (btf, "R__start_BTF"),
               (btf + len(table), "R__stop_BTF"), (btf + len(table), "D__end_rodata")]
    data = make_image(0x1000, modern_kallsyms=True, version="6.12.0", extra_symbols=symbols)
    data[btf:btf + len(table)] = table
    struct.pack_into(f"<{len(words) + 2}I", data, entry, *words, BTI, RET)
    struct.pack_into("<2I", data, 0x2A0, add_w0(2), RET)
    struct.pack_into("<2I", data, report, BTI, RET)
    link = branch(caller + 4, entry) | 0x80000000
    struct.pack_into("<5I", data, caller, BTI, NOP if skipped else link, RET, BTI, RET)
    if patched:
        record, storage = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
        struct.pack_into("<iiHBB", data, record, entry + 4 - record, storage - record - 4,
                         37, 4, 4)
        struct.pack_into("<I", data, storage, add_w0(2))
    return data


def timer_initializer(*, key_size=0, key_type=5, duplicate=False, supply=False):
    records = [("int", 1 << 24, 4, 0x01000020), ("char", 1 << 24, 1, 8),
               (0, 2 << 24, 2), ("lock_class_key", 4 << 24, key_size), (0, 2 << 24, 4),
               ("lockdep_map", 4 << 24, 0), ("timer_list", 4 << 24, 16), (0, 2 << 24, 7),
               (0, 13 << 24 | 1, 0, 0, 8), (0, 2 << 24, 9), ("unsigned", 1 << 24, 4, 32),
               (0, 13 << 24 | 5, 0, "timer", 8, "func", 10, "flags", 11,
                "name", 3, "key", key_type), ("init_timer_key", 12 << 24 | 1, 12),
               (0, 13 << 24 | 1, 1, "object", 8), ("start_object", 12 << 24 | 1, 14)]
    if duplicate:
        records.append(("lock_class_key", 4 << 24, 0))
    table, btf = scalar_btf(records), 0x800
    symbols = [(0x200, "Tinit_timer_key"), (0x240, "Tstart_object"), (0x260, "Tafter_object"),
               (btf, "D__start_rodata"), (btf, "R__start_BTF"),
               (btf + len(table), "R__stop_BTF"), (btf + len(table), "D__end_rodata")]
    data = make_image(0x1000, modern_kallsyms=True, extra_symbols=symbols)
    data[btf:btf + len(table)] = table
    struct.pack_into("<4I", data, 0x200, BTI, 0xF900001F, NOP, RET)
    # Leave x3/x4 untouched, or explicitly supply NULL for both parameters.
    struct.pack_into("<8I", data, 0x240, BTI, 0xAA0003E1, 0x2A1F03E2, 0xAA1F03E3 if supply else NOP,
                     0xAA1F03E4 if supply else NOP, branch(0x254, 0x200) | 0x80000000, 0x528000E0, RET)
    return data


def with_efi_stub(data):
    """Map a small Image with matching file offsets and RVAs from 0x200."""
    image = bytearray(data)
    image.extend(bytes(-len(image) % 0x200))
    pe = 0xC0
    opt = pe + 24
    struct.pack_into("<II8xQ32xII", image, 0, 0x91005A4D, branch(4, 0x1000),
                     len(image), 0x644D5241, pe)
    struct.pack_into("<4sHH12xHH", image, pe, b"PE\0\0", 0xAA64, 1, 160, 0x206)
    struct.pack_into("<H14xI12xII16xII4xH", image, opt, 0x20B, 0x1000, 0x200,
                     0x200, len(image), 0x200, 10)
    text = len(image) - 0x200
    struct.pack_into("<8sIIII12xI", image, opt + 160, b".text", text, 0x200,
                     text, 0x200, 0x60000020)
    return image


def initcall_image(*, shadow=False, step=8, group=None, name="pool8_init", stub=None, change=None,
                   local_type=2, public_type=2, duplicate=False, linkage=0, alias=False):
    # The slot is global in text. The actual initializer has its own
    # private definition and follows the code at the other end of the slot.
    stub = stub or "__initstub__kmod_pool__37_75_pool8_init6"
    func = 12 << 24
    records = [("int", 1 << 24, 4, 0x01000020),
               (0, 13 << 24, 1), (0, 13 << 24 | 1, 1, "arg", 1),
               (0, 13 << 24, 0), (stub, func, public_type),
               (name, func | linkage, local_type)]
    if duplicate:
        records.append(records[-1])
    nested = change in ("ready", "forward", "late", "early")
    if nested:
        records.append(("take_input", func, 3))
    blob, btf, slot = scalar_btf(records), 0x800, 0x600 + step
    body = [0xd503233f]
    if shadow:
        body.append(0xf800865e)
    body.extend([0xa9bf7bfd, 0x910003fd])
    call = len(body)
    body.extend([0, 0xa8c17bfd])
    if shadow:
        body.append(0xf85f8e5e)
    body.extend([0xd50323bf, RET])
    if change == "discard":
        body.insert(call + 1, 0x2a1f03e0)  # mov w0, wzr
    entry = 0x200 + len(body) * 4
    body[call] = branch(0x200 + call * 4, entry) | 0x80000000
    if change == "argument":
        body[call - 1] = 0x52800020  # mov w0, #1
    if change == "shadow":
        body[-3] = NOP
    next_call = 0x340
    value = {"read": 0x11000400, "unchanged": NOP,
             "indirect_result": 0xaa0803f3}.get(change, 0xd28000e0)
    local = [BTI, value, RET]
    if change == "budget":
        local[1:1] = [NOP] * 32
    if nested:
        # The nested call takes a single int, prepared here or forwarded.
        dest = branch(entry + 16, next_call) | 0x80000000
        local = [BTI, 0xa9bf7bfd, NOP, NOP if change == "forward" else 0x52800040,
                 dest, NOP, NOP, 0xd28000e0, 0xa8c17bfd, RET]
    end = entry + 4 * len(local)
    if change == "redirect":
        body[call] = branch(0x200 + call * 4, end) | 0x80000000
    labels = [(0x200, "t" + stub + ".cfi"), (entry, "t" + name), (end, "Tother"),
              (0x600, "T__cfi_jt_start"), (slot, "T" + stub),
              (btf, "D__start_rodata"), (btf + len(blob), "D__end_rodata")]
    if group:
        labels.extend([(0x400, "T__cfi_check"), (0x450, "t__cfi_check_fail"),
                       (0x600, f"t__typeid__ZTSF{group}E_global_addr"),
                       (slot + 3 * step, "T__cfi_jt_end")])
        for i in (1, 2):
            labels.extend([(0x280 + i * 32, f"tlocal_{i}"),
                           (slot + i * step, f"tlocal_{i}.cfi_jt")])
        if change == "invalid_btf":
            labels.append((btf, "R__start_BTF"))
    else:
        labels.extend([(slot + step, "T__cfi_jt_end"), (btf, "R__start_BTF"),
                       (btf + len(blob), "R__stop_BTF")])
    if alias:
        labels.append((entry, "tother_init"))
    if nested:
        labels += [(next_call, "Ttake_input"), (next_call + 12, "Tafter_input")]
    if change in ("early", "late"):
        labels += [(0x700, "D__start___jump_table"), (0x710, "D__stop___jump_table")]
    data = make_image(0x1000, modern_kallsyms=True, extra_symbols=labels)
    if group:
        write_cfi_check(data, step, 0x600, True, 0x400, 0x450)
        if change == "unchecked":
            struct.pack_into("<I", data, 0x414, NOP)
        for i in (1, 2):
            at, site = 0x280 + i * 32, slot + i * step
            struct.pack_into("<3I", data, at, BTI, 0x528000e0, RET)
            if step == 8:
                struct.pack_into("<I", data, site, BTI)
                site += 4
            struct.pack_into("<I", data, site, branch(site, at))
    else:
        data[btf:btf + len(blob)] = blob
    struct.pack_into(f"<{len(body)}I", data, 0x200, *body)
    if nested:
        struct.pack_into("<5I", data, next_call, BTI, 0x11000400, RET, BTI, RET)
    if change in ("early", "late"):
        patch = entry + (8 if change == "early" else 20)
        struct.pack_into("<iiq", data, 0x700, patch - 0x700, patch + 8 - 0x704, 0x900 - 0x708)
    # The next entry must establish the local extent before type binding.
    next_entry = RET if change == "unsized" else BTI
    struct.pack_into(f"<{len(local) + 2}I", data, entry, *local, next_entry, RET)
    if step == 8:
        struct.pack_into("<I", data, slot, BTI)
        slot += 4
    struct.pack_into("<I", data, slot, branch(slot, 0x200))
    return data, entry


def check_initcall_links(neverd, folder):
    path, output = folder / "initcall.bin", folder / "initcall.c"
    opts = [str(path), "--loader=binary", "--processor=aarch64",
            "--load-base=0x540000", "--no-debug"]

    def listing(mode, **settings):
        data, entry = initcall_image(**settings)
        path.write_bytes(data)
        subprocess.run([neverd, mode, *opts, f"--func={0x540000 + entry:#x}",
                        "-o", str(output)], check=True, capture_output=True)
        return output.read_text()

    # With only the mov x0, #7 the width and signedness are ambiguous.
    # Try both slot sizes, both frame layouts and both sources of the type.
    for mode in ("decompile", "fast-decompile"):
        for case in ({}, dict(step=4, shadow=True), dict(group="iv"),
                     dict(group="iv", step=4, shadow=True),
                     dict(change="ready"), dict(change="late"),
                     dict(stub="__initstub__kmod_dev2__0_9_pool8_init5s"),
                     dict(stub="__initstub__kmod_pool__21_55_pool8_initearly")):
            text = listing(mode, **case)
            assert re.search(r"\bint32_t pool8_init\((?:void)?\)", text), text
            assert "return 7;" in text, text

    # Fast exposes the original unsigned result in this fixture. Change
    # each witness separately. A wrapper which synthesizes zero after
    # its BL cannot corroborate the called function's return type.
    for case in (dict(change="discard"), dict(change="argument"),
                 dict(change="forward"), dict(change="early"), dict(change="indirect_result"),
                 dict(change="read"), dict(change="unchanged"), dict(change="unsized"),
                 dict(change="budget"), dict(change="redirect"), dict(shadow=True, change="shadow"),
                 dict(duplicate=True), dict(linkage=1), dict(local_type=3),
                 dict(local_type=4), dict(public_type=3), dict(alias=True),
                 dict(stub="__initstub__kmod_pool__37_75_pool_init6"),
                 dict(stub="__initstub__kmod_pool__3x_75_pool8_init6"),
                 dict(stub="__initstub__kmod_pool__37_75_pool8_init8"),
                 dict(group="vv"), dict(group="iv", change="unchecked"),
                 dict(group="iv", change="discard"), dict(group="iv", change="unchanged"),
                 dict(group="iv", change="unsized"),
                 dict(group="iv", change="invalid_btf"), dict(group="iv", alias=True)):
        text = listing("fast-decompile", **case)
        # The ambiguous spelling can fall back to an address name.
        found = re.search(r"(?m)^(\w+) (?:pool8_init|sub_[0-9A-Fa-f]+)\(", text)
        assert found and found[1] != "int32_t", (case, text)


def check_cfi_scalar_groups(neverd, folder):
    path, output = folder / "kernel", folder / "group.c"
    opts = [str(path), "--loader=binary", "--processor=aarch64",
            "--load-base=0x540000", "--no-debug"]
    check, fail, jt, btf = 0x400, 0x450, 0x600, 0x800
    # A static BTF name can refer to another translation unit. It states
    # int finish_queue(int value) but the checked address has type void(void).
    strings = b"\0int\0value\0finish_queue\0"
    records = (struct.pack("<4I", 1, 1 << 24, 4, 0x01000020) +
               struct.pack("<5I", 0, 13 << 24 | 1, 1, 5, 1) +
               struct.pack("<3I", 11, 12 << 24, 2))
    table = (struct.pack("<HBBIIIII", 0xEB9F, 1, 0, 24, 0, len(records), len(records),
                         len(strings)) + records + strings)

    def build(step, encoding="vv", extra=(), public=False):
        hashed = "finish_local." + "0123456789abcdef" * 2
        auth = step == 8 and not public
        body = "tfinish_queue.cfi" if public else "Tfinish_queue"
        slot = "Tfinish_queue" if public else "tfinish_queue.cfi_jt"
        symbols = [(0x200, body), (0x220, "tfinish_local"), (0x220, "t" + hashed),
                   (0x240, "Toutside_group"), (check - 4 * auth, "T__cfi_check"),
                   (fail, "t__cfi_check_fail"), (jt, "T__cfi_jt_start"),
                   (jt, f"t__typeid__ZTSF{encoding}E_global_addr"),
                   (jt + step, slot), (jt + step * 2, f"t{hashed}.cfi_jt"),
                   (jt + step * 3, "toutside_group.cfi_jt"), (jt + step * 4, "T__cfi_jt_end"),
                   (btf, "D__start_rodata"), (btf + len(table), "D__end_rodata")]
        if not public:
            symbols.extend([(btf, "R__start_BTF"), (btf + len(table), "R__stop_BTF")])
        data = make_image(0x1000, extra_symbols=symbols + list(extra), modern_kallsyms=True)
        if not public:
            data[btf:btf + len(table)] = table
        for i, at in enumerate((0x200, 0x220, 0x240), 1):
            struct.pack_into("<3I", data, at, BTI, 0x528000E0, RET)
            site = jt + step * i
            if step == 8:
                struct.pack_into("<I", data, site, BTI)
                site += 4
            struct.pack_into("<I", data, site, branch(site, at))
        return write_cfi_check(data, step, jt, public, check, fail)

    unlabelled = unlabelled_cfi_group

    def listing(image, mode, at):
        path.write_bytes(image)
        subprocess.run([neverd, mode, *opts, f"--func={0x540000 + at:#x}", "-o", str(output)],
                       check=True)
        return output.read_text()

    # A local function can share a BTF name with another copy. Check
    # the reached body and both arms of its link validation independently.
    for mode in ("decompile", "fast-decompile"):
        for name, reg, first in (("__list_del_entry", 3, False), ("__list_del_entry", 10, True),
                                 ("__list_add", 8, False), ("list_add", 14, False),
                                 ("list_add_tail", 11, True)):
            image = local_link_image(name, reg=reg, reversed_arms=first)
            text = listing(image, mode, 0x210)
            match = re.search(rf"\bvoid {name}(?:_\d+)?\(([^)]*)\)", text)
            assert match and re.search(r"\bnode\b", match[1]), text
            # Register-based listings put the BTF name in a block comment.
            params = re.sub(r"/\*.*?\*/", "", match[1]).split(",")
            count = 1 if "del" in name else 3 if name == "__list_add" else 2
            assert len(params) == count and all(p.count("*") == 1 for p in params), text
        for change in (dict(field=32), dict(duplicate=True), dict(pointer=5),
                       dict(checker="__list_add_valid_or_report"), dict(patched=True),
                       dict(edit=(2, 0xEB00001F)),  # compare node with itself
                       dict(edit=(3, 0x54000100)),  # reversed failure condition
                       dict(edit=(8, 0xF9000128)),  # wrong link offset
                       dict(name="list_add", edit=(4, 0xFA401000)),  # wrong fallback flags
                       dict(name="__list_add", edit=(3, 0xEB02001F))):
            text = listing(local_link_image(**change), mode, 0x210)
            assert not re.search(r"\b(?:__)?list_\w+\([^)]*\bnode\b", text), text

    for options in ({}, dict(supply=True)):
        text = listing(timer_initializer(**options), "fast-decompile", 0x240)
        assert re.search(r"int32_t start_object\(void\s*\*[^,)]*object[^,)]*\)", text), text
    for options in (dict(duplicate=True), dict(key_size=8), dict(key_type=3)):
        text = listing(timer_initializer(**options), "fast-decompile", 0x240)
        assert re.search(r"start_object\([^)]*, [^)]*x4", text), text

    # The same Image can be opened through its EFI header. Exercise the
    # default loader and a single function so no callee summary is available.
    # A separate path has no saved binary-loader settings from listing().
    efi = folder / "efi-kernel"
    for options in ({}, dict(key_size=8), dict(duplicate=True)):
        efi.write_bytes(with_efi_stub(timer_initializer(**options)))
        if not options:
            info = json.loads(subprocess.check_output(
                [neverd, "info", str(efi), "--no-debug", "--json"]))
            assert info["format"] == "PE", info
        subprocess.run([neverd, "fast-decompile", str(efi), "--no-debug",
                        "--func=0x240", "-o", str(output)], check=True)
        text = output.read_text()
        if options:
            assert re.search(r"start_object\([^)]*, [^)]*x4", text), text
        else:
            assert re.search(r"int32_t start_object\(void\s*\*[^,)]*object[^,)]*\)", text), text
            assert text.count("/* unused */") == 2, text

    # A known direct exit can corroborate a private void result when
    # the other arm calls an unknown function. The name alone cannot
    # decide the result or supply a parameter name.
    for options in ({}, dict(other=1), dict(result=1), dict(patch=0x258),
                    dict(extra=[(0x240, "talias")])):
        image = local_void_exits_image(**options)
        # cbz x0, direct / blr x0 / b done / direct: bl put_item
        struct.pack_into("<10I", image, 0x240, BTI, PUSH_LR, 0xB4000060, 0xD63F0000,
                         branch(0x250, 0x258), branch(0x254, 0x320) | 0x80000000,
                         NOP, NOP, POP_LR, RET)
        path.write_bytes(image)
        subprocess.run([neverd, "fast-decompile", *opts, "-o", str(output)], check=True)
        text = output.read_text()
        header = next(line for line in text.splitlines() if " finish_item(" in line
                      and not line.startswith(" "))
        assert header.startswith("void ") == (not options), (options, header)
        assert "/* item */" not in header, header

    # An ignored callback context cannot introduce an input into a
    # caller that sets its own return value. The callback keeps its ABI.
    for options in ({}, dict(patch=0x268),
                    dict(helper="Tcpu_hyp_init_features", change=(0x304, NOP))):
        image = context_callback_image(**options)
        text = listing(image, "fast-decompile", 0x240)
        assert "int32_t run_callback()" in text and "do_update(/* unused */ x0);" in text, text
    text = listing(context_callback_image(), "fast-decompile", 0x260)
    assert "void do_update(void *x0 /* discard */)" in text, text
    for options in (dict(param="user"), dict(change=(0x26C, 0xB4000040)),  # cbz x0
                    dict(change=(0x268, 0xAA0003E8)),  # mov x8, x0
                    dict(patch=0x268, storage=0xD53CD048),
                    dict(change=(0x304, 0xD2800041)),  # changes x1
                    dict(change=(0x304, 0xF2800040)),  # movk reads x0
                    dict(change=(0x300, NOP)), dict(change=(0x270, 0xD63F0100)),
                    dict(patch=0x304, storage=NOP), dict(change=(0x270, 0xD4000002)),
                    dict(change=(0x270, branch(0x270, 0x300))),
                    dict(change=(0x278, NOP)), dict(change=(0x250, 0x11000400))):
        text = listing(context_callback_image(**options), "fast-decompile", 0x240)
        assert "/* unused */" not in text and "run_callback(void *x0)" in text, text
    text = listing(context_callback_image(change=(0x248, 0xD2800040)), "fast-decompile", 0x240)
    assert "do_update(2);" in text and "/* unused */" not in text, text

    for mode in ("decompile", "fast-decompile"):
        # A local void(void) signature needs a return with the original
        # x0 and no read of an incoming parameter on either arm.
        text = listing(local_void_image(), mode, 0x240)
        assert re.search(r"\bvoid work_done\((?:void)?\)", text), text
        text = listing(local_void_image(distant=True), mode, 0x240)
        assert re.search(r"\bvoid work_done\((?:void)?\)", text), text
        for options in (dict(result=1), dict(duplicate=True), dict(patched=True),
                        dict(extra=[(0x240, "tother")]),
                        dict(distant=True, change=(56, 0x91000406)),  # read x0 at the join
                        dict(distant=True, change=(12, NOP)),  # x8 survives the budget
                        dict(change=(2, 0xB4000040)),  # cbz x0, done
                        dict(change=(2, NOP))):  # the only path overwrites x0
            text = listing(local_void_image(**options), mode, 0x240)
            assert not re.search(r"\bvoid work_done\((?:void)?\)", text), text
        # A forward or backward call can independently corroborate
        # the result. A different TU can leave a named, unused parameter.
        for options in ({}, dict(address=0x200), dict(change=(5, 0xF85F8E5E)),
                        dict(record=True, change=(2, NOP)), dict(padding=27),
                        dict(extra=[(0x240, "tread_item." + "a" * 32)])):
            text = listing(local_exit_image(**options), mode, 0x240)
            assert re.search(r"int32_t read_item\(void\s*\*[^)]*\bitem\b", text), text
        # ADD x11, x1, #181 reads an undeclared input. Its register cache
        # slot collides with the preceding ADD x0, x0, #4.
        for options in (dict(public_result=2), dict(second=True), dict(extra=[(0x240, "tother")]),
                        dict(extra=[(0x240, "tread_item." + "a" * 32), (0x2C0, "tread_item")]),
                        dict(record=True, different=True, change=(2, NOP)),
                        dict(change=(3, 0x9102D42B)), dict(padding=28),
                        dict(change=(2, NOP)), dict(change=(5, NOP)), dict(change=(6, 0x91000400))):
            text = listing(local_exit_image(**options), mode, 0x240)
            assert not re.search(r"read_item\([^)]*\bitem\b", text), text
        # A direct call may end in a shared epilogue. Distinct direct
        # exits must agree on void, even if the return block is earlier.
        for route in ("shared", "backward", "single", "separate"):
            text = listing(local_void_exits_image(path=route), mode, 0x240)
            assert re.search(r"\bvoid finish_item\(void\s*\*[^)]*\bitem\b", text), (route, text)
        for options in (dict(other=1), dict(result=1), dict(path="separate", other=1),
                        dict(path="backward", other=1), dict(spare=True),
                        dict(change=(2, 0x91000420)), dict(change=(3, 0xB4000061)),
                        dict(extra=[(0x240, "talias")]), dict(extra=[(0x320, "Talias")]),
                        dict(extra=[(0x380, "tfinish_item")]), dict(target="Wput_item"),
                        dict(target="tput_item"), dict(local="wfinish_item"),
                        dict(change=(6, branch(0x258, 0x324) | 0x80000000)),
                        dict(change=(8, NOP)), dict(change=(9, 0xD65F0000)),
                        dict(path="single", change=(5, branch(0x254, 0x264))),
                        dict(path="single", change=(5, branch(0x254, 0x300))),
                        dict(path="single", change=(8, 0x91000400)),
                        dict(path="single", change=(5, branch(0x254, 0x254))),
                        *(dict(patch=at) for at in (0x248, 0x250, 0x254, 0x258, 0x260))):
            text = listing(local_void_exits_image(**options), mode, 0x240)
            assert not re.search(r"finish_item\([^)]*\bitem\b", text), (options, text)
        # A later call and branch cannot independently validate a
        # field whose entry proof stopped at a system register read.
        for restore in (POP_LR, NOP):
            text = listing(local_member_image(after_system=restore), mode, 0x240)
            assert not re.search(r"read_item\([^)]*\bitem\b", text), text
        # Both selector arms stay inside the function. All exit calls
        # and the shared restoration must be beyond the selector.
        for options, site, change, target, accepted in (
                ({}, 4, None, 0x25C, True),
                ({}, 4, (4, branch(0x250, 0x25C)), None, True),
                (dict(other=1), 4, None, 0x25C, False),
                (dict(result=1), 4, None, 0x25C, False),
                (dict(spare=True), 4, None, 0x25C, False),
                (dict(target="Wput_item"), 4, None, 0x25C, False),
                (dict(extra=[(0x240, "talias")]), 4, None, 0x25C, False),
                ({}, 4, (2, 0x91001020), 0x25C, False),
                ({}, 4, (8, NOP), 0x25C, False),
                ({}, 4, None, 0x268, False),
                ({}, 4, None, 0x23C, False),
                ({}, 2, (2, NOP), 0x25C, False),
                ({}, 5, None, None, False),
                ({}, 6, None, None, False),
                ({}, 6, (6, NOP), 0x260, False),
                ({}, 8, (8, NOP), 0x254, False)):
            image = local_void_exits_image(patch=0x240 + 4 * site, **options)
            words = [BTI, PUSH_LR, 0x91001000, 0xB4000080, NOP,
                     branch(0x254, 0x300) | 0x80000000, branch(0x258, 0x260),
                     branch(0x25C, 0x320) | 0x80000000, POP_LR, RET]
            if change:
                words[change[0]] = change[1]
            struct.pack_into("<10I", image, 0x240, *words)
            alt = 0x1000 + REPLACEMENT_OFFSET
            struct.pack_into("<I", image, alt, branch(alt, target) if target else NOP)
            text = listing(image, mode, 0x240)
            found = re.search(r"\bvoid finish_item\(void\s*\*[^)]*\bitem\b", text)
            assert bool(found) == accepted, (options, site, change, target, text)
        # The group supplies anonymous parameter types. Keep the local
        # argument name only after the independent call proof agrees.
        for at in (0x240, 0x608):
            text = listing(named_cfi_local(), mode, at)
            assert re.search(r"\bint32_t [\w.]+\([^)]*\bitem\b", text), text
        for options in (dict(encoding="jPi"), dict(encoding="ii"), dict(encoding="iPii"),
                        dict(second=True), dict(public_result=2)):
            text = listing(named_cfi_local(**options), mode, 0x240)
            assert not re.search(r"\bread_item\([^)]*\bitem\b", text), (options, text)
        # An independent public callee takes the same record. A bare
        # pointer can pass in x0, or be restored from x19 at the join.
        for options in ({}, dict(second=True)):
            text = listing(local_record_call_image(**options), mode, 0x240)
            assert re.search(r"int32_t read_item\(void\s*\*[^)]*\bitem\b", text), text
            if options:
                assert re.search(r"read_item\([^)]*\bspare\b", text), text
        for options in (dict(different=True), dict(patched=True),
                        dict(change=(3, 0x2A0003E0)),              # truncated pointer
                        dict(change=(4, 0xB9401009)),              # incompatible field
                        dict(second=True, change=(5, 0x52800033)),  # one path writes w19
                        dict(second=True, change=(5, 0xB9400048)),  # undeclared x2
                        dict(second=True, change=(5, 0x35FFFFE1))):  # back edge
            text = listing(local_record_call_image(**options), mode, 0x240)
            assert not re.search(r"read_item\([^)]*\bitem\b", text), text
        for options in ({}, dict(call="right"), dict(second=True, change=0x0B010000)):
            text = listing(adjacent_local_image(**options), mode, 0x234)
            assert re.search(r"int32_t adjust_count\(int32_t [^,)]*\bamount\b", text), text
            assert ("spare" in text) == bool(options.get("second")), text
        for options in (dict(reverse=True), dict(between=True), dict(second=True),
                        dict(missing=True), dict(external=True), dict(right="Wlast_step"),
                        dict(right="tlast_step"), dict(local="wadjust_count"),
                        dict(extra=[(0x220, "Talias")]), dict(extra=[(0x240, "talias")]),
                        dict(extra=[(0x234, "talias")]), dict(extra=[(0x284, "tadjust_count")]),
                        dict(change=0x528000E0),  # never reads amount
                        dict(change=0x0B010000),  # also reads undeclared w1
                        dict(change=0x11001C20),  # w1 instead of w0
                        dict(call="neither"), dict(patch=0x228), dict(patch=0x238),
                        dict(skip=True)):
            text = listing(adjacent_local_image(**options), mode, 0x234)
            assert not re.search(r"adjust_count\([^)]*\bamount\b", text), (options, text)
        # A second, independently typed global calls the same local.
        # Only one caller is adjacent in both tables.
        for options in (dict(missing=True), dict(call="right", left="Wfirst_step")):
            image = adjacent_local_image(other="Tafter_step", **options)
            text = listing(image, mode, 0x234)
            assert re.search(r"int32_t adjust_count\(int32_t [^,)]*\bamount\b", text), text
        for options in (dict(call="right"), dict(call="neither"), dict(skip=True),
                        dict(between=True), dict(second=True), dict(external=True),
                        dict(other="Wafter_step"), dict(other="tafter_step"),
                        dict(extra=[(0x254, "Talias")]), dict(extra=[(0x220, "Talias")]),
                        dict(extra=[(0x234, "talias")]), dict(extra=[(0x278, "tadjust_count")]),
                        dict(change=0x0B010000), dict(change=0x528000E0),
                        *(dict(patch=at) for at in (0x228, 0x238, 0x25C))):
            image = adjacent_local_image(**{"missing": True, "other": "Tafter_step", **options})
            text = listing(image, mode, 0x234)
            assert not re.search(r"adjust_count\([^)]*\bamount\b", text), (options, text)
        for site, word in ((0x220, NOP), (0x234, NOP), (0x254, NOP), (0x25C, NOP),
                           (0x258, branch(0x258, 0x264)), (0x25C, branch(0x25C, 0x234)),
                           (0x264, NOP), (0x25C, branch(0x25C, 0x238) | 0x80000000)):
            image = adjacent_local_image(missing=True, other="Tafter_step")
            struct.pack_into("<I", image, site, word)
            text = listing(image, mode, 0x234)
            assert not re.search(r"adjust_count\([^)]*\bamount\b", text), (site, text)
        image = adjacent_local_image(missing=True)
        # Two BL sites in one function are still just one caller.
        struct.pack_into("<I", image, 0x224, branch(0x224, 0x234) | 0x80000000)
        assert "amount" not in listing(image, mode, 0x234)
        for options in ({}, dict(aggregate=True), dict(patch=3),
                        dict(nested=True), dict(store=True),
                        dict(pair=True), dict(edit=(2, 0xB9800808)),  # ldrsw x8, [x0, #8]
                        dict(copied=True), dict(guarded=True),
                        dict(second=True, edit=(1, 0x2A0103E2))):
            text = listing(local_member_image(**options), mode, 0x240)
            assert re.search(r"int32_t read_item\(void\s*\*[^)]*\bitem\b", text), text
            assert ("amount" in text) == bool(options.get("second")), text
        for options in (dict(alias=True), dict(duplicate=True), dict(field=12),
                        dict(bitfield=True), dict(second=True),
                        dict(patch=0), dict(patch=1), dict(patch=2),
                        dict(copied=True, edit=(1, 0x2A0003E9)),  # copy W0
                        dict(copied=True, edit=(2, 0x2A1F03E9)),  # kill X9 via W9
                        dict(guarded=True, edit=(2, 0xB4000049)),  # join at second load
                        dict(guarded=True, edit=(3, 0xB9400929)),  # first load kills X9
                        dict(guarded=True, edit=(4, 0xB940092A)),  # repeat one field
                        dict(guarded=True, edit=(5, 0x2A0703E0)),  # undeclared input
                        dict(guarded=True, patch=4),
                        dict(edit=(1, 0xAA1F03E0)),  # replace x0
                        dict(edit=(1, 0x2A1F03E0)),  # replace w0
                        dict(edit=(1, 0xB4000060)),  # field is past a branch
                        dict(pair=True, field=4),  # missing first field
                        dict(nested=True, field=12),  # offset is padding
                        dict(store=True, field=4),  # no first store destination
                        dict(store=True, edit=(3, 0x29010408)),  # reads undeclared w1
                        dict(pair=True, bitfield=True),  # incomplete first field
                        dict(edit=(2, 0x29412808)),  # missing second field
                        dict(pair=True, edit=(2, 0x29402808)),  # offset zero
                        dict(pair=True, edit=(2, 0x29C12808)),  # writes x0
                        dict(edit=(2, 0x39802008)),  # ldrsb reads only one byte
                        dict(edit=(2, 0x79401008)),  # partial field
                        dict(edit=(2, 0xB9400008)),  # offset zero
                        dict(edit=(3, 0x2A0703E0)),  # undeclared input w7
                        dict(edit=(3, 0xB9401009))):  # conflicting offset
            text = listing(local_member_image(**options), mode, 0x240)
            assert not re.search(r"read_item\([^)]*\bitem\b", text), (options, text)
        # A jump to the first loop test can follow a complete member read.
        # The skipped return must still be reachable from the test.
        for options, change, accepted in (
                ({}, None, True), (dict(nested=True), None, True),
                (dict(field=12), None, False), (dict(alias=True), None, False),
                (dict(duplicate=True), None, False), (dict(second=True), None, False),
                (dict(bitfield=True), None, False), ({}, (1, 0x79401000), False),
                ({}, (0, NOP), False), ({}, (1, 0xB9400820), False),
                ({}, (2, branch(0x248, 0x24C)), False),
                ({}, (2, branch(0x248, 0x240)), False),
                ({}, (2, branch(0x248, 0x25C)), False), ({}, (4, NOP), False),
                *((dict(patch=i), None, False) for i in (0, 1, 2, 4, 5))):
            image = local_member_image(guarded=True, **options)
            words = [BTI, 0xB9400800, branch(0x248, 0x250), RET, 0x34FFFFE0, add_w0(1), RET]
            if change:
                words[change[0]] = change[1]
            struct.pack_into("<7I", image, 0x240, *words)
            text = listing(image, mode, 0x240)
            found = re.search(r"int32_t read_item\(void\s*\*[^)]*\bitem\b", text)
            assert bool(found) == accepted, (options, change, text)
        # A local which owns a NOP/B alternative has a preassigned
        # length. Recheck both arms before using the earlier field read.
        for options, change, target, accepted in (
                ({}, None, 0x254, True), ({}, None, 0x258, True),
                ({}, (3, branch(0x24C, 0x254)), None, True),
                (dict(nested=True), None, 0x254, True),
                (dict(alias=True), None, 0x254, False),
                (dict(duplicate=True), None, 0x254, False),
                (dict(field=12), None, 0x254, False),
                (dict(bitfield=True), None, 0x254, False),
                (dict(second=True), None, 0x254, False),
                ({}, None, 0x25C, False), ({}, None, 0x23C, False),
                ({}, (1, 0xB9400C00), 0x254, False),
                ({}, (2, NOP), 0x254, False),
                ({}, (3, RET), 0x254, False),
                ({}, (4, branch(0x250, 0x25C)), 0x254, False),
                ({}, (5, branch(0x254, 0x25C)), 0x254, False),
                ({}, (6, NOP), 0x254, False)):
            image = local_member_image(guarded=True, patch=3, **options)
            words = [BTI, 0xB9400800, 0x34000080, NOP, add_w0(1), RET, RET]
            if change:
                words[change[0]] = change[1]
            struct.pack_into("<7I", image, 0x240, *words)
            slot = 0x1000 + REPLACEMENT_OFFSET
            replacement = branch(slot, target) if target else NOP
            struct.pack_into("<I", image, slot, replacement)
            text = listing(image, mode, 0x240)
            found = re.search(r"int32_t read_item\(void\s*\*[^)]*\bitem\b", text)
            assert bool(found) == accepted, (options, change, target, text)
        # An MRS from SP_EL0 into a temporary can precede the member
        # read. It overwrites a saved copy like any other definition.
        for word, options, expected in (
                (0xD5384108, {}, True), (0xD5384111, {}, True),
                (0xD5384108, dict(pair=True), True),
                (0xD5384108, dict(nested=True), True),
                (0xD5384108, dict(copied=True), True),
                (0xD5384109, dict(copied=True), False),
                (0xD5384108, dict(field=12), False),
                (0xD5384108, dict(second=True), False),
                (0xD5384100, {}, False), (0xD5384107, {}, False),
                (0xD5384112, {}, False), (0xD538411F, {}, False),
                (0xD53BD048, {}, False), (0xD5184108, {}, False)):
            position = 2 if options.get("copied") else 1
            image = local_member_image(edit=(position, word), **options)
            text = listing(image, mode, 0x240)
            found = re.search(r"int32_t read_item\(void\s*\*[^)]*\bitem\b", text)
            assert bool(found) == expected, (hex(word), options, text)
        # Equal offsets need not denote the same record. Check the
        # actual X0 reaching a direct call, including a prior overwrite.
        for different, replace, accepted in (
                (False, False, True), (True, False, False), (True, True, True)):
            image = local_record_call_image(different=different, field=True)
            struct.pack_into("<3I", image, 0x24C, 0xD5384108, 0xB9400808,
                             0xAA1F03E0 if replace else NOP)
            text = listing(image, mode, 0x240)
            found = re.search(r"int32_t read_item\(void\s*\*[^)]*\bitem\b", text)
            assert bool(found) == accepted, (different, replace, text)
        # A TPIDR read before the field can change EL without changing
        # the temporary it writes. No other replacement qualifies.
        for word, position, copied, patch, expected in (
                (0xD538D088, 1, False, None, True),
                (0xD538D091, 1, False, None, True),
                (0xD538D087, 1, False, None, False),
                (0xD538D092, 1, False, None, False),
                (0xD53BD048, 1, False, None, False),
                (0xD538D088, 1, False, 0xD53CD048, True),
                (0xD538D088, 1, False, 0xD53CD049, False),
                (0xD538D088, 1, False, 0xD51CD048, False),
                (0xD538D088, 1, False, NOP, False),
                (0xD538D088, 2, True, 0xD53CD048, True),
                (0xD538D089, 2, True, 0xD53CD049, False)):
            image = local_member_image(edit=(position, word), copied=copied)
            if patch is not None:
                record = 0x1000 + TABLE_OFFSET
                replacement = 0x1000 + REPLACEMENT_OFFSET
                site = 0x240 + 4 * position
                struct.pack_into("<iiHBB", image, record, site - record,
                                 replacement - record - 4, 37, 4, 4)
                struct.pack_into("<I", image, replacement, patch)
            text = listing(image, mode, 0x240)
            found = re.search(r"int32_t read_item\(void\s*\*[^)]*\bitem\b", text)
            assert bool(found) == expected, (hex(word), position, patch, text)
        for step in (4, 8):
            image = build(step)
            text = listing(image, mode, 0x200)
            assert re.search(r"\bvoid finish_queue\((?:void)?\)", text), text
            text = listing(image, mode, 0x220)
            assert re.search(r"\bvoid finish_local\((?:void)?\)", text), text
            text = listing(image, mode, 0x240)
            assert not re.search(r"\bvoid outside_group\(", text), text
            # A label alone cannot override the BTF definition. Break
            # either the unsigned test or the path to __cfi_check_fail.
            for at in (check + 20, check + 36 + 8 * (step == 8)):
                broken = bytearray(image)
                struct.pack_into("<I", broken, at, NOP)
                text = listing(broken, mode, 0x200)
                assert "value" in text and "int32_t finish_queue(" in text, text
        integer = listing(build(4, encoding="iv"), mode, 0x200)
        assert re.search(r"\bint32_t finish_queue\((?:void)?\)", integer), integer
        for other in ("t__typeid__ZTSFivE_global_addr", "t__typeid__unsupported"):
            ambiguous = build(8, extra=((jt, other),))
            text = listing(ambiguous, mode, 0x200)
            assert "value" in text and "int32_t finish_queue(" in text, text
        # Without a type label two distinct global declarations and all
        # three checked branches are required. A different pointee does
        # not corroborate a group, even when its ABI is also int(void *).
        for step in (4, 8):
            image = unlabelled(step)
            text = listing(image, mode, 0x240)
            assert re.search(r"\bint32_t local_callback\(void\s*\*", text), text
            text = listing(image, mode, 0x260)
            assert "outside_group(void *" not in text, text
            # A patch can publish the body before the CFI check has
            # supplied its type. Only the unique, stable entry qualifies.
            for opts in ({}, dict(offset=4), dict(binding="t"), dict(binding="W"),
                         dict(alias=True), dict(changed=True)):
                patched = cfi_alternative_owner(step, **opts)
                item = listing(patched, mode, 0x240)
                typed = re.search(r"\bint32_t handle_event\(void\s*\*", item)
                assert bool(typed) == (not opts), (step, opts, item)
            # The BTF names remain exclusive to their original functions.
            image = btf_cfi_group(step)
            text = listing(image, mode, 0x240)
            assert re.search(r"\bint32_t local_callback\(void\s*\*", text), text
            assert "context" not in text, text
            assert "context" in listing(image, mode, 0x200)
            for options in (dict(conflicting=True), dict(second="Wpublic_two"),
                            dict(extra=[(0x220, "Talias")]),
                            dict(extra=[(jt + step, "t__typeid__unsupported")])):
                text = listing(btf_cfi_group(step, **options), mode, 0x240)
                assert not re.search(r"local_callback\(void\s*\*", text), text
            struct.pack_into("<I", image, jt + 2 * step - 4, NOP)
            text = listing(image, mode, 0x240)
            assert not re.search(r"local_callback\(void\s*\*", text), text
            # Three independent static definitions, including a local
            # hash alias. Each implementation keeps its own argument names.
            text = listing(private_cfi_group(step), mode, 0x240)
            assert "int32_t local_callback(" in text and "owner" in text, text
            assert "first" not in text and "second" not in text, text
            for options in (dict(conflict=True), dict(duplicate=True), dict(extra=[(0x220, "tother")]),
                            dict(extra=[(0x310, "tworker_b")])):
                text = listing(private_cfi_group(step, **options), mode, 0x240)
                assert "owner" not in text, text
            # Direct globals can corroborate a local only inside the same
            # complete range. Each body keeps its own parameter names.
            for public in (1, 2):
                image = private_cfi_group(step, public=public)
                text = listing(image, mode, 0x240)
                assert "int32_t local_callback(" in text and "owner" in text, text
                assert "first" not in text and "second" not in text, text
                assert "first" in listing(image, mode, 0x200)
            for options in (dict(conflict=True), dict(duplicate=True),
                            dict(extra=[(0x200, "Talias")]),
                            dict(extra=[(0x310, "Tworker_a")])):
                text = listing(private_cfi_group(step, public=1, **options), mode, 0x240)
                assert "owner" not in text, text
            for at, word in ((0x204, cbz_w1(0x204, 0x21C)),
                             (jt + 2 * step - 4, NOP)):
                image = private_cfi_group(step, public=1)
                struct.pack_into("<I", image, at, word)
                text = listing(image, mode, 0x240)
                assert "owner" not in text, text
            for backward in (False, True):
                text = listing(shared_cfi_test(step, backward=backward), mode, 0x240)
                assert "int32_t local_callback(" in text and "owner" in text, text
            # Keep both edges relative to the shared block. A call,
            # conditional edge, second hop or out-of-bounds target does
            # not establish that the group base reaches this test.
            for change in ((0x408, branch(0x408, 0x418) | 0x80000000),
                           (0x408, cbz_w1(0x408, 0x418)),
                           (0x408, branch(0x408, 0x448)),
                           (0x408, branch(0x408, 0x400)),
                           (0x418, branch(0x418, 0x41C)),
                           (0x424, NOP), (0x428, NOP), (0x43C, NOP)):
                text = listing(shared_cfi_test(step, change=change), mode, 0x240)
                assert "owner" not in text, change
            assert "owner" not in listing(shared_cfi_test(step, conflict=True), mode, 0x240)

            for shared in (False, True):
                image = single_cfi_test(step, shared=shared)
                text = listing(image, mode, 0x200)
                assert re.search(r"\bint32_t worker_a\(void\s*\*", text), text
                text = listing(image, mode, 0x220)
                assert not re.search(r"\bint32_t worker_b\(void\s*\*", text), text
            # The single address requires the exact comparison, two
            # exits and one label. Reject changes to any of them.
            for change in ((0x400, 0x90000009), (0x408, 0xEB09003F),
                           (0x40C, 0x54000120), (0x40C, 0x54000101),
                           (0x410, NOP), (0x430, NOP), (0x434, NOP),
                           (0x600 + 2 * step - 4, NOP)):
                text = listing(single_cfi_test(step, change=change), mode, 0x200)
                assert not re.search(r"\bint32_t worker_a\(void\s*\*", text), change
            for options in (dict(encoding=None), dict(encoding="iP"),
                            dict(patched=0x408), dict(patched=0x40C),
                            dict(extra=[(0x600 + step, "t__typeid__ZTSFivE_global_addr")])):
                text = listing(single_cfi_test(step, **options), mode, 0x200)
                assert not re.search(r"\bint32_t worker_a\(void\s*\*", text), options

        enum = private_cfi_group(8, encoding="6resultPv", result="result")
        text = listing(enum, mode, 0x240)
        assert "uint32_t local_callback(" in text and "owner" in text, text
        wrong = private_cfi_group(8, encoding="6resultPv", result="different")
        assert "owner" not in listing(wrong, mode, 0x240)
        for encoding, different in (("iPvS_", False), ("iPvS_", True), ("iPvS0_", False)):
            image = private_cfi_group(4, encoding=encoding, repeated=True, different=different)
            text = listing(image, mode, 0x240)
            assert ("owner" in text and "right" in text) == (not different and encoding == "iPvS_"), text
        show = unlabelled(8, "Tdevice_show_bool", first="Tdevice_show_int")
        text = listing(show, mode, 0x240)
        assert re.search(r"\bint64_t local_callback\(void\s*\*[^,]+, void\s*\*[^,]+, void\s*\*", text), text
        store = unlabelled(8, "Tdevice_store_bool", first="Tdevice_store_int")
        text = listing(store, mode, 0x240)
        assert re.search(r"\bint64_t local_callback\([^)]*, uint64_t ", text), text
        for step in (4, 8):
            work = unlabelled(step, "Tphy_state_machine", first="Twb_workfn")
            text = listing(work, mode, 0x240)
            assert re.search(r"\bvoid local_callback\(void\s*\*[^,)]*\)", text), text
            seq = unlabelled(step, "Tudp_seq_start", first="Ttcp_seq_start")
            text = listing(seq, mode, 0x240)
            assert re.search(r"\bvoid\s*\*\s*local_callback\(void\s*\*[^,]+, void\s*\*", text), text
            # Pointer width alone cannot make an urb a work_struct.
            for mismatch in (unlabelled(step, "Tusb_init_urb", first="Twb_workfn"),
                             unlabelled(step, "Ttcp_seq_next", first="Ttcp_seq_start")):
                text = listing(mismatch, mode, 0x240)
                assert re.search(r"\blocal_callback\((?:void)?\)", text), text
        broken = unlabelled(8)
        struct.pack_into("<I", broken, jt + 16, NOP)
        patched = unlabelled(8)
        field = 0x1000 + TABLE_OFFSET
        struct.pack_into("<i", patched, field, jt + 12 - field)
        for image in (broken, patched, unlabelled(8, "Tgenphy_resume"),
                      unlabelled(8, "Tdevice_store_int", first="Tdevice_show_int"),
                      unlabelled(8, "tpm_generic_resume"),
                      unlabelled(8, "Tpm_generic_suspend"),
                      unlabelled(8, extra=((0x220, "Tother_alias"),)),
                      unlabelled(8, extra=((jt + 8, "t__typeid__ZTSFivzE_global_addr"),)),
                      unlabelled(8, version="5.10.209-android13-1")):
            text = listing(image, mode, 0x240)
            assert re.search(r"\blocal_callback\((?:void)?\)", text), text
        # A checked group can state the complete scalar argument list of
        # a private body, even when its implementation ignores the inputs.
        params = listing(build(4, "iPK4itemj"), mode, 0x220)
        assert re.search(r"\bint32_t finish_local\(void\s*\*[^,]+, uint32_t ", params), params
        for bad in ("iP12item", "iP04item", "iP4itemz", "i4item", "ijv", "i" + "j" * 9):
            text = listing(build(4, bad), mode, 0x220)
            assert re.search(r"\bfinish_local\((?:void)?\)", text), text
        # A copied W register crosses a join. Only a test outside the stated
        # byte or halfword needs a wider input, both here and at the CFI slot.
        mov, lsl12, lsr8 = 0x2A0003E9, 0x53144C09, 0x53087C09
        for encoding, op, bit, width in (("jhPv", mov, 7, 8), ("jhPv", mov, 13, 32),
                                         ("jtPv", mov, 15, 16), ("jtPv", mov, 16, 32),
                                         ("jhPv", lsl12, 13, 8), ("jhPv", lsl12, 20, 32),
                                         ("jhPv", lsr8, 0, 32)):
            image = build(8, encoding)
            # Copy or shift w0 into w9; cbz x1,test; str wzr,[x1]; test: tbz w9,#bit,done;
            # str wzr,[x1,#4]; done: mov w0,#1; ret
            struct.pack_into("<8I", image, 0x220, BTI, op, 0xB4000041, 0xB900003F,
                             0x36000049 | (bit << 19), 0xB900043F, 0x52800020, RET)
            # mov w0,#0x2001; mov x1,xzr; bl finish_local; ret
            struct.pack_into("<4I", image, 0x240, 0x52840020, 0xAA1F03E1,
                             branch(0x248, 0x220) | 0x80000000, RET)
            path.write_bytes(image)
            subprocess.run([neverd, mode, *opts, "-o", str(output)], check=True)
            text = output.read_text()
            types = re.findall(r"^uint32_t finish_local[\w.]*\(uint(\d+)_t \w+,", text, re.M)
            assert types == [str(width)] * 2, text
            assert "no recovered semantics at 0x540230" not in text, text
            if op == mov and bit == 13:
                assert "finish_local(0x2001," in text, text
        # No BTF, a public slot and a checker saving LR only on failure.
        public = build(8, "vP4item", public=True)
        for at in (0x200, jt + 8):
            text = listing(public, mode, at)
            assert re.search(r"\bvoid finish_queue[\w.]*\(void\s*\*", text), text
        for offset in (4, 12, 16, 20):
            bad = bytearray(public)
            struct.pack_into("<I", bad, check + 32 + offset, NOP)
            text = listing(bad, mode, 0x200)
            assert not re.search(r"\bfinish_queue[\w.]*\(void\s*\*", text), text


def logged_access_image(*, weak=False, duplicate=False, bad_width=False, replacement=None):
    """Two local copies per BTF name, with inline and static-key log sites."""
    strings, records = bytearray(b"\0"), bytearray()

    def name(value):
        pos = len(strings)
        strings.extend(value.encode() + b"\0")
        return pos

    for width in (1, 4, 8):
        records.extend(struct.pack("<4I", name(f"u{8 * width}"), 1 << 24, width, 8 * width))
    records.extend(struct.pack("<3I", 0, 2 << 24, 0))  # type 4, void *

    def prototype(result, *parameters):
        records.extend(struct.pack("<3I", 0, 13 << 24 | len(parameters), result))
        for field, kind in parameters:
            records.extend(struct.pack("<2I", name(field), kind))

    addr = ("bus_register", 4)
    prototype(2, addr)
    prototype(0, ("payload_byte", 1), addr)
    hook = [("width", 2 if bad_width else 1), ("addr", 4), ("caller", 3)]
    prototype(0, *hook)
    prototype(0, ("value", 3), *hook)
    hooks = ("log_read_mmio", "log_post_read_mmio", "log_write_mmio", "log_post_write_mmio")
    for spelling, kind in [("readl_relaxed", 5), ("writeb", 6), *zip(hooks, (7, 8, 8, 8))]:
        records.extend(struct.pack("<3I", name(spelling), 12 << 24, kind))
    if duplicate:
        records.extend(struct.pack("<3I", name("readl_relaxed"), 12 << 24, 5))
    table = (struct.pack("<HBBIIIII", 0xEB9F, 1, 0, 24, 0, len(records), len(records),
                         len(strings)) + records + strings)
    jumps, btf = 0x700, 0x800
    symbols = [(jumps, "D__start___jump_table"), (jumps + 32, "D__stop___jump_table"),
               (btf, "D__start_rodata"), (btf, "R__start_BTF"),
               (btf + len(table), "R__stop_BTF"), (btf + len(table), "D__end_rodata")]
    code = {}

    def body(at, label, words):
        symbols.append((at, label))
        if at == 0x200 and replacement is not None:
            words.append(replacement)  # stored after the return, installed at the load
        code[at] = words
        end = at + 4 * len(words)
        symbols.append((end, f"tend_{at:x}"))
        code[end] = [BTI, RET]

    for i, spelling in enumerate(hooks):
        body(0x500 + i * 0x10, ("W" if weak and not i else "T") + spelling, [BTI, RET])

    def call(site, target):
        return branch(site, target) | 0x80000000

    # Both hooks take the saved return address from [sp, #24]. Leaving
    # the caller argument untouched would forward a live-in x2 or x3.
    caller_x2, caller_x3 = 0xF9400FE2, 0xF9400FE3
    # Preserve the pointer in x19. Only the post hook takes a 64-bit value.
    body(0x200, "treadl_relaxed", [
        BTI, PUSH_LR, 0xA9BF53F3, 0xAA0003F3, 0x52800400, 0xAA1303E1,
        caller_x2, call(0x21C, 0x500), 0xB9400274, 0xAA1403E0, 0x52800401, 0xAA1303E2,
        caller_x3, call(0x234, 0x510), 0x2A1403E0, 0xA8C153F3, POP_LR, RET])
    # strb w20,[x19] uses the original byte, not the widened logger operand.
    body(0x300, "twriteb", [
        BTI, PUSH_LR, 0xA9BF53F3, 0xAA0103F3, 0x2A0003F4, 0x92401E80,
        0x52800101, 0xAA1303E2, caller_x3, call(0x324, 0x520), 0x39000274,
        0x92401E80, 0x52800101, 0xAA1303E2, caller_x3, call(0x33C, 0x530),
        0xA8C153F3, POP_LR, RET])
    body(0x380, "twriteb", [BTI, 0x39000020, RET])  # no hooks
    body(0x400, "treadl_relaxed", [
        BTI, PUSH_LR, 0xA9BF53F3, 0xAA0003F3, NOP, 0xB9400274, NOP,
        0x2A1403E0, 0xA8C153F3, POP_LR, RET,
        0x52800400, 0xAA1303E1, caller_x2, call(0x438, 0x500), branch(0x43C, 0x414),
        0xAA1403E0, 0x52800401, 0xAA1303E2, caller_x3, call(0x450, 0x510), branch(0x454, 0x41C)])
    data = make_image(0x1000, version="6.6.0", extra_symbols=symbols, modern_kallsyms=True)
    if replacement is not None:
        rec = 0x1000 + TABLE_OFFSET
        struct.pack_into("<iiHBB", data, rec, 0x220 - rec, 0x248 - rec - 4, 17, 4, 4)
    for at, words in code.items():
        struct.pack_into(f"<{len(words)}I", data, at, *words)
    for rec, site, target in ((jumps, 0x410, 0x42C), (jumps + 16, 0x418, 0x440)):
        struct.pack_into("<iiq", data, rec, site - rec, target - rec - 4, btf - rec - 8)
    data[btf:btf + len(table)] = table
    return data


def check_logged_access(neverd, folder):
    path, output = folder / "kernel", folder / "access.c"
    base = 0x570000
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}",
            "--no-debug"]
    for mode in ("decompile", "fast-decompile"):
        def listing(at, image):
            path.write_bytes(image)
            subprocess.run([neverd, mode, *opts, f"--func={base + at:#x}", "-o", str(output)],
                           check=True)
            # A referenced static key can also expose the BTF strings in
            # a data initializer. Only the selected signature is evidence.
            text = output.read_text()
            name = "readl_relaxed" if at in (0x200, 0x400) else "writeb"
            signature = re.search(rf"(?m)^\w+ {name}(?:_\d+)?\([^)]*\)(?=\s*\{{)", text)
            assert signature, text
            return signature[0]

        good = logged_access_image()
        for at in (0x200, 0x400):
            text = listing(at, good)
            assert re.search(r"uint32_t readl_relaxed(?:_\d+)?\([^)]*bus_register", text), text
        # LDR W20, [X19] may become LDAR W20, [X19]. Changing either
        # register, the width or the direction invalidates the proof.
        for word in (0x88DFFE74, 0x88DFFE75, 0x88DFFE54, 0xC8DFFE74, 0x889FFE74):
            text = listing(0x200, logged_access_image(replacement=word))
            assert ("bus_register" in text) == (word == 0x88DFFE74), (hex(word), text)
        text = listing(0x300, good)
        assert re.search(r"void writeb\(uint8_t [^)]*payload_byte[^)]*bus_register", text), text
        assert "payload_byte" not in listing(0x380, good)
        if mode == "fast-decompile":
            # A local listing cannot inspect the logger. If it passes a
            # still-live caller argument, keep that observed input.
            for entry, pos, reg in ((0x200, 0x218, "x2"), (0x300, 0x320, "x3")):
                image = bytearray(good)
                struct.pack_into("<I", image, pos, NOP)
                text = listing(entry, image)
                assert "bus_register" not in text and reg in text, text
        for option in ("weak", "duplicate", "bad_width"):
            assert "bus_register" not in listing(0x200, logged_access_image(**{option: True}))
        for entry, pos, word in (
                (0x200, 0x210, 0x52800200),  # width disagrees with access
                (0x200, 0x214, 0x2A0803E0),  # clobber w0
                (0x200, 0x214, 0xAA0803F3),  # clobber saved pointer
                (0x200, 0x220, 0xF9400274),  # ldr x20, [x19]
                (0x200, 0x234, NOP), (0x200, 0x244, NOP),
                (0x300, 0x310, 0x52800034),  # constant store
                (0x300, 0x328, 0x39400274),  # load instead of store
                (0x400, 0x710, 0)):           # missing selector
            image = bytearray(good)
            struct.pack_into("<I", image, pos, word)
            assert "bus_register" not in listing(entry, image), (mode, hex(pos))


def check_preserved_destination(neverd, folder):
    path, output = folder / "kernel", folder / "destination.c"
    base = 0x560000
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}",
            "--no-debug"]
    # mov x8,x0; ldrb w9,[x1],#1; strb w9,[x8],#1; cbnz w9,loop
    copy = [BTI, 0xAA0003E8, 0x38401429, 0x38001509, 0x35FFFFC9]
    # cbz x2,done; mov x8,x0; strh w1,[x8],#2; subs x2,x2,#1; b.ne loop
    fill = [BTI, 0xB40000A2, 0xAA0003E8, 0x78002501, 0xF1000442, 0x54FFFFC1, RET]
    code, symbols = [], []
    for name, words in (("Tstrcpy", copy + [RET]),
                        ("Tmemset16", fill),
                        ("Tstrcat", copy + [0x2A1F03E0, RET]),  # mov w0,wzr
                        ("tmemset32", fill[:3] + [0xB8004501] + fill[4:]),
                        ("Tmemset64", fill),  # wrong store width
                        ("Tafter", [BTI, RET])):
        symbols.append((0x200 + len(code) * 4, name))
        code.extend(words)
    data = make_image(0x1000, extra_symbols=symbols, modern_kallsyms=True)
    struct.pack_into(f"<{len(code)}I", data, 0x200, *code)
    path.write_bytes(data)
    for mode in ("decompile", "fast-decompile"):
        for at, name in symbols[:-1]:
            subprocess.run([neverd, mode, *opts, f"--func={base + at:#x}", "-o", str(output)],
                           check=True)
            text = output.read_text()
            if name in ("Tstrcpy", "Tmemset16"):
                if mode == "decompile":
                    assert "return dest;" in text, text
                    if name == "Tmemset16":
                        assert "uint16_t value" in text and "count" in text, text
                else:
                    assert "*x0 /* dest */" in text and "return x0;" in text, text
                    if name == "Tmemset16":
                        assert "uint16_t x1 /* value */" in text and "x2 /* count */" in text, text
            else:
                assert "dest" not in text, text


def check_guarded_trap(sizes):
    # Neither endpoint has BTF. The early guard must target the final
    # trap itself, with a closed return path through all intervening words.
    def extent(*, first=BTI, following=PACIASP, last=0xD42AA240,
               guard=cbz_w1(0x204, 0x214), mid=NOP, before=RET,
               patch=None, replacement=NOP, alias=None, conflict=None):
        labels = [(0x200, "tcheck_bounds"), (0x218, "Tafter_trap"), (0x224, "Tafter")]
        if alias:
            labels.append((alias, "Tduplicate"))
        data = make_image(0x1000, extra_symbols=labels, modern_kallsyms=True)
        struct.pack_into("<9I", data, 0x200, first, guard, mid, add_w0(1), before,
                         last, following, add_w0(2), RET)
        if patch is not None:
            slot, dest = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
            struct.pack_into("<iiHBB", data, slot, patch - slot, dest - slot - 4, 37, 4, 4)
            struct.pack_into("<I", data, dest, replacement)
            if conflict is not None:
                slot += 12
                struct.pack_into("<iiHBB", data, slot, conflict - slot, dest - slot - 4, 38, 4, 4)
        return sizes(data).get(0x200, 0)

    for word in (cbz_w1(0x204, 0x214), 0x54000081, 0x37000082, 0xB5000081):
        assert extent(guard=word) == 24, hex(word)
    assert extent(first=PACIASP, following=BTI, last=0xD4200020) == 24
    # BUG, debug, KCFI and HLT do not qualify as terminal guards.
    for word in (0xD4210000, 0xD43E0000, 0xD4304520, 0xD4400000):
        assert extent(last=word) == 0, hex(word)
    for word in (NOP, cbz_w1(0x204, 0x218), cbz_w1(0x204, 0x210),
                 0x5400008E, 0x5400008F, 0x3400009F, 0xB700009F):
        assert extent(guard=word) == 0, hex(word)
    assert extent(guard=NOP, before=cbz_w1(0x210, 0x214)) == 0
    for word in (RET, 0, branch(0x208, 0x218), branch(0x208, 0x210), 0xD61F0100):
        assert extent(mid=word) == 0, hex(word)
    assert extent(first=NOP) == extent(following=NOP) == 0
    for at in (0x200, 0x210, 0x214, 0x218):
        assert extent(alias=at) == 0, hex(at)
    # The unmodelled CBZ -> NOP site invalidates this proof even without
    # type information. A patch can also remove either entry pad.
    for at in (0x200, 0x204, 0x218):
        assert extent(patch=at) == 0, hex(at)
    assert extent(patch=0x218, replacement=RET) == 0
    assert extent(mid=0xD538D088, patch=0x208, replacement=0xD53CD048) == 24

    # A modelled selector has an independent owner. Conflicting sites
    # or shared instruction storage leave no such proof.
    assert extent(patch=0x210) == 24
    assert extent(patch=0x210, conflict=0x210) == 0
    assert extent(patch=0x214, conflict=0x214) == 0
    assert extent(patch=0x200, replacement=RET, conflict=0x1004) == 0


def check_split_extents(sizes):
    def split(start=0x400, *, full=False, name="tpublic_one.cold", extra=()):
        image = kcfi_definitions(extra=[(start, name), (start + 8, "tend_cold"), *extra])
        if full:
            hot = (BTI, cbz_w1(0x214, 0x21C), branch(0x218, start), RET)
        else:
            hot = (BTI, branch(0x214, start), RET, 0x4A12BC0D)
        struct.pack_into("<4I", image, 0x210, *hot)
        struct.pack_into("<2I", image, start, add_w0(3),
                         branch(start + 4, 0x21C if full else 0x218))
        return image

    # Either file order, with or without a word before the next FUNC.
    # The only path to the return at 0x218 goes through the cold part.
    for start in (0x180, 0x400):
        assert sizes(split(start))[0x210] == 12
        assert sizes(split(start, full=True))[0x210] == 16
    for image in (split(name="tdifferent.cold"), split(name="Tpublic_one.cold"),
                  split(extra=[(0x400, "talias")]), split(extra=[(0x210, "talias")]),
                  split(extra=[(0x350, "tpublic_one.cold")])):
        assert sizes(image)[0x210] == 0

    for at, word in ((0x214, branch(0x214, 0x404)), (0x400, PACIASP),
                     (0x400, branch(0x400, 0x218)), (0x404, NOP),
                     (0x404, branch(0x404, 0x21C)), (0x404, branch(0x404, 0x220)),
                     (0x404, branch(0x404, 0x218) | 0x80000000)):
        image = split()
        struct.pack_into("<I", image, at, word)
        assert sizes(image)[0x210] == 0, (at, word)
    image = split()
    struct.pack_into("<II", image, 0x400, cbz_w1(0x400, 0x218), 0xD4200020)
    assert sizes(image)[0x210] == 0
    for site, storage in ((0x400, 0x1000 + REPLACEMENT_OFFSET), (0x1004, 0x404)):
        image = split()
        record = 0x1000 + TABLE_OFFSET
        struct.pack_into("<iiHBB", image, record, site - record, storage - record - 4,
                         37, 4, 4)
        assert sizes(image)[0x210] == 0


def check_table_extents(sizes):
    # cmp w8,#1 / b.hi default, followed by a compact two-case table.
    # Signed word offsets use the second block as their origin.
    def dispatch(width=1, *, change=None, end=0x820, offsets=None, patch=0,
                 second=False, third=None, back=False, alt=None, suffix=None, hole=0):
        after = 0x288 if second else 0x244
        if suffix is not None:
            after += 4 + hole
        labels = [(0x200, "tdispatch"), (after, "tafter_dispatch"),
                  (0x800, "D__start_rodata"), (end, "D__end_rodata")]
        if patch:
            labels += [(0x700, "D__start___jump_table"), (0x710, "D__stop___jump_table")]
        image = make_image(0x1000, extra_symbols=labels, modern_kallsyms=True)
        load = {1: 0x3868692B, 2: 0x7868792B, 4: 0xB8A8792B}[width]
        words = [BTI, NOP, 0x51000408, 0x7100051F, 0x54000168,
                 0x90000009, 0x91200129, 0x100000CA if width == 4 else 0x1000008A,
                 load, 0x8B0B014A if width == 4 else 0x8B0B094A, 0xD61F0140,
                 0x52800060, RET, 0x528000C0, RET, 0x52800120, RET, BTI, RET]
        if change:
            for site, word in change:
                words[(site - 0x200) // 4] = word
        struct.pack_into(f"<{len(words)}I", image, 0x200, *words)
        values = offsets or ((-8, 0) if width == 4 else (0, 2))
        struct.pack_into({1: "<2B", 2: "<2H", 4: "<2i"}[width], image, 0x800, *values)
        if patch:
            struct.pack_into("<iiq", image, 0x700, 0x204 - 0x700, patch - 0x704, 0x800 - 0x708)
        if second:
            # The default arm falls through to a second dispatch.
            struct.pack_into("<I", image, 0x240, NOP)
            image[0x244:0x290] = image[0x200:0x24C]
            struct.pack_into("<I", image, 0x25C, 0x91204129)  # second table at 0x810
            struct.pack_into("<2B", image, 0x810, 0, 2)
            struct.pack_into("<3I", image, 0x284, RET, BTI, RET)
            if third:
                struct.pack_into("<I", image, 0x20C, 0x7100091F)
                image[0x802] = (third - 0x22C) // 4
            if back:
                struct.pack_into("<I", image, 0x248, cbz_w1(0x248, 0x21C))
        if suffix is not None:
            slot, dest = 0x1000 + TABLE_OFFSET, after - 4 - hole
            struct.pack_into("<iiHBB", image, slot, suffix - slot, dest - slot - 4, 37, 4, 4)
            struct.pack_into("<I", image, dest, add_w0(2))
            struct.pack_into("<2I", image, after, BTI, RET)
        if alt:
            site, new = alt
            slot, dest = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
            struct.pack_into("<iiHBB", image, slot, site - slot, dest - slot - 4, 37, 4, 4)
            struct.pack_into("<I", image, dest, new)
        return sizes(image)[0x200]

    for width in (1, 2, 4):
        assert dispatch(width) == 0x44, width
        assert dispatch(width, patch=0x21C) == 0, width
        assert dispatch(width, end=0x800 + width) == 0, width
        assert dispatch(width, offsets=(0, 0)) == 0, width
        # The replacement is stored immediately after the last return.
        assert dispatch(width, suffix=0x204) == 0x44, width
    assert dispatch(suffix=0x204, second=True) == 0x88
    assert dispatch(suffix=0x204, hole=4) == 0
    assert dispatch(suffix=0x208) == 0  # overwrites the reaching index
    assert dispatch(suffix=0x800) == 0  # overwrites the table
    assert dispatch(suffix=0x204, offsets=(0, 6)) == 0  # case enters storage
    assert dispatch(suffix=0x204, change=[(0x240, NOP)]) == 0
    for op in (branch(0x22C, 0x244), branch(0x22C, 0x244) | 0x80000000):
        assert dispatch(suffix=0x204, change=[(0x22C, op)]) == 0
    # A data alternative can invalidate the bound, dispatch or table.
    # Elsewhere in this body only a transfer can defeat the proof.
    for at in (0x208, 0x20C, 0x214, 0x218, 0x21C, 0x220, 0x224, 0x800):
        assert dispatch(alt=(at, NOP)) == 0, hex(at)
    for at in (0x204, 0x22C):
        assert dispatch(change=[(at, 0xD538D088)], alt=(at, 0xD53CD048)) == 0x44
    early = [(0x204, cbz_w1(0x204, 0x23C))]
    assert dispatch(change=early) == 0x44
    assert dispatch(change=early, alt=(0x204, NOP)) == 0
    assert dispatch(4, offsets=(-8, 1)) == 0  # misaligned
    assert dispatch(4, offsets=(-8, -16)) == 0  # jumps into the dispatch
    assert dispatch(1, offsets=(0, 6)) == 0  # next function
    assert dispatch(1, offsets=(0, 3)) == 0  # leaves an unreachable word
    # W8 must be defined immediately before a W comparison used with X8.
    # A 64-bit comparison or zero-extending offset needs no such definition.
    assert dispatch(change=[(0x208, NOP)]) == 0
    assert dispatch(change=[(0x208, NOP), (0x20C, 0xF100051F)]) == 0x44
    assert dispatch(change=[(0x208, NOP), (0x220, 0x3868492B)]) == 0x44
    assert dispatch(change=[(0x20C, 0x7100091F), (0x210, 0x54000162)]) == 0x44
    for target in range(0x20C, 0x22C, 4):
        assert dispatch(change=[(0x204, cbz_w1(0x204, target))]) == 0, hex(target)
    for site, word in ((0x208, 0xD1000408), (0x20C, 0x7100053F), (0x210, 0x54000160),
                       (0x214, 0x90000008), (0x218, 0x91200109), (0x21C, 0x10000088),
                       (0x220, 0x3867692B), (0x224, 0x8B0B014A), (0x228, 0xD61F0120)):
        assert dispatch(change=[(site, word)]) == 0, hex(site)

    assert dispatch(patch=0x23C) == 0x44
    assert dispatch(second=True) == 0x88
    assert dispatch(second=True, third=0x24C) == 0x88
    assert dispatch(second=True, third=0x250) == 0
    assert dispatch(second=True, back=True) == 0
    # An unrelated move can separate the index definition from its
    # comparison. A branch into that move must not bypass the definition.
    for word, expected in ((0xAA0103E9, 0x44), (0xAA0103E8, 0),
                           (0xF81F0FE9, 0x44), (0xA9402009, 0)):
        assert dispatch(change=[(0x204, 0x51000408), (0x208, word)]) == expected
    assert dispatch(change=[(0x22C, cbz_w1(0x22C, 0x208)), (0x204, 0x51000408),
                            (0x208, 0xAA0103E9)]) == 0
    assert dispatch(change=[(0x208, 0xB85F8008)]) == 0x44

    # The optimizer can schedule an independent argument setup inside
    # a dispatch and put the prologue in just one case.
    def scheduled(*, change=(), label=False, call=False):
        labels = [(0x200, "tdispatch"), (0x250, "tafter_dispatch"),
                  (0x800, "D__start_rodata"), (0x820, "D__end_rodata")]
        if label:
            labels.append((0x234, "Tnamed_case"))
        image = make_image(0x1000, extra_symbols=labels, modern_kallsyms=True)
        words = [BTI, 0x51000408, cbz_w1(0x208, 0x248), 0x7100051F, 0x540001C8,
                 0x90000009, 0x91200129, 0xAA0103E0, 0x100000AA, 0x3868692B,
                 0x8B0B094A, 0x2A1F03E2, 0xD61F0140, PACIASP, AUTIASP, RET,
                 0x528000C0, RET, 0x52800120, RET, BTI, RET]
        if call:
            words[-1:] = [branch(0x254, 0x234) | 0x80000000, RET]
        for site, word in change:
            words[(site - 0x200) // 4] = word
        struct.pack_into(f"<{len(words)}I", image, 0x200, *words)
        struct.pack_into("<2B", image, 0x800, 0, 3)
        return sizes(image)

    result = scheduled()
    assert result[0x200] == 0x50 and 0x234 not in result, result
    assert 0x234 in scheduled(label=True)
    assert 0x234 in scheduled(call=True)
    # A write to the index, table pointer or sum invalidates the proof.
    # So does an edge around the compare or into an interleaved move.
    for site, word in ((0x21C, 0xAA0103E8), (0x21C, 0xAA0103E9), (0x22C, 0x2A1F03EA),
                       (0x208, cbz_w1(0x208, 0x214)), (0x240, branch(0x240, 0x21C))):
        assert scheduled(change=[(site, word)])[0x200] == 0, hex(site)

    # A short compare can go back to the defining write, but cannot
    # bypass it by entering the compare, guard or address calculation.
    for op in (0x74C20001, 0xF5010001):
        for target in (0x204, 0x20C, 0x210, 0x214, 0x248):
            edge = op | ((((target - 0x240) // 4) & 0x1FF) << 5)
            expected = 0x50 if target in (0x204, 0x248) else 0
            assert scheduled(change=[(0x240, edge)])[0x200] == expected, hex(edge)

    # The W copy after b.hi both carries the checked input and clears
    # its upper half. The store and SXTW preserve NZCV and live data.
    def copied(*changes, before=0xF81F83A9, between=0x93407C25):
        setup = [(0x204, 0x7100041F), (0x208, before), (0x20C, 0x540001E8),
                 (0x210, 0x2A0003E8), (0x214, 0x90000009), (0x218, between),
                 (0x21C, 0x91200129)]
        return scheduled(change=setup + list(changes))[0x200]

    assert copied() == 0x50
    for store in (0xF90007EA, 0xB90007EA, 0xA9007BFD, 0xA9BF7BFD):
        assert copied(before=store) == 0x50, hex(store)
    for setup in (PACIASP, 0xD10083FF, 0x910003FD, NOP):
        assert copied(between=setup) == 0x50, hex(setup)
    for site, word in ((0x204, 0x7100043F), (0x208, 0x7100083F),
                       (0x208, 0xF8008401), (0x208, 0xAA0103E0),
                       (0x20C, 0x540001E0), (0x210, 0xAA0003E8),
                       (0x210, 0x2A0103E8), (0x210, 0x2A1F03E8),
                       (0x218, 0x93407C28), (0x218, 0xAA0103E9),
                       (0x218, 0x91000529), (0x240, branch(0x240, 0x208)),
                       (0x240, branch(0x240, 0x210)), (0x240, branch(0x240, 0x21C))):
        assert copied((site, word)) == 0, (hex(site), hex(word))

    # The copy may follow either instruction of the address pair.
    for after in (False, True):
        middle = [0x90000009, 0x2A0003E8, 0x91200129]
        if after:
            middle[1:] = reversed(middle[1:])
        changes = [(0x210, NOP), *zip((0x214, 0x218, 0x21C), middle)]
        assert copied(*changes) == 0x50
        # ADRP clobbers the copied source, or the copy clobbers the base.
        assert copied(*changes, (0x214, 0x90000000), (0x218 if after else 0x21C, 0x91200009)) == 0
        assert copied(*changes, (0x21C if after else 0x218, 0x2A0003E9)) == 0
    for word in (0xA9410660, 0xF940410A, 0xB8404041, 0x0A050083, 0x39000003,
                 0x12800041, 0x5100DC62, 0x8B040062):
        assert copied(between=word) == 0x50, hex(word)
    for word in (0xA9412260, 0x29422261, 0xA9410668, 0x29420669,
                 0xF9404108, 0x0A050088, 0x8B040069):
        assert copied(between=word) == 0, hex(word)
    assert copied(before=0x31000022) == 0  # adds w2, w1, #0
    for word in (0x13801008, 0x13801028):  # ROR and EXTR define W8
        assert scheduled(change=[(0x204, word)])[0x200] == 0x50

    # A W compare can guard an X index after a zero-extending write.
    # Either LDP destination works. A field can start above bit 31.
    for word in (0x71000808, 0x13037C08, 0x531F7808, 0x29410408, 0x29412001,
                 0x1A820028, 0x13003C08, 0xD3489C08, 0xD360FC08, 0x92407C08):
        assert scheduled(change=[(0x204, word)])[0x200] == 0x50, hex(word)
    for word in (0xD348A008, 0xD35FFC08, 0x92408008, 0xA940A001, 0x28C12001,
                 0xF1000808, 0x9343FC08, 0x9A820028, 0x29412008):
        assert scheduled(change=[(0x204, word)])[0x200] == 0, hex(word)
    for word in (0x92401C02, 0x12000802, 0xD348A802, 0x53034402, 0xAA000022,
                 0xB2640FE2, 0x32040FE2, 0xD378DC22, 0x53087C22, 0xF28000E2,
                 0x72800102, 0xB3781C02, 0x9348FC02, 0xB9800822):
        assert copied(before=word) == 0x50, hex(word)
        assert copied(between=word) == 0x50, hex(word)
        assert copied(before=word & ~31) == 0, hex(word)
        assert copied(between=word & ~31 | 9) == 0, hex(word)
        assert scheduled(change=[(0x22C, word & ~31 | 10)])[0x200] == 0, hex(word)
    # Reject flag changes and reserved encodings for shifts and masks.
    for word in (0xF2401C22, 0x72003C22, 0x53434402, 0x53234402, 0x53038402,
                 0xD308A802, 0x72C00102, 0x12400802, 0x9240FC02):
        assert copied(before=word) == 0, hex(word)

    # Compare immediately after an add, subtract or unsigned offset load.
    # A store, widening load or write to a different register cannot bound X8.
    for word in (0x110003E8, 0x31400508, 0x517FFFE8, 0x71000108,
                 0xB97FFFE8, 0x39400108, 0x79403C28):
        assert scheduled(change=[(0x208, word)])[0x200] == 0x50, hex(word)
    for word in (0x91000408, 0xF1000108, 0xB9800028, 0xF9400028,
                 0xB9000028, 0x39000028, 0x79000028, 0x11000409):
        assert scheduled(change=[(0x204, NOP), (0x208, word)])[0x200] == 0, hex(word)

    # A dense bit field bounds the table even without a default edge.
    # Place it before, between and after the table address instructions.
    def masked(word=0x12000408, *, order=1, width=1, trim=False, end=0x810,
               change=(), offsets=None, patch=None):
        prefix = [] if trim else [BTI, NOP]
        setup = [0x90000009, 0x91200129]
        setup.insert(order, word)
        load = {1: 0x3868692B, 2: 0x7868792B, 4: 0xB8A8792B}[width]
        words = prefix + setup + [
            0x100000CA if width == 4 else 0x1000008A, load,
            0x8B0B014A if width == 4 else 0x8B0B094A, 0xD61F0140,
            0x52800060, RET, 0x528000C0, RET, 0x52800120, RET]
        labels = [(0x200, "tdense_cases"), (0x200 + len(words) * 4, "tafter_cases"),
                  (0x800, "D__start_rodata"), (end, "D__end_rodata")]
        if trim:
            # A markerless entry still needs an independent BTF definition.
            table = scalar_btf([(0, 13 << 24, 0), ("dense_cases", 12 << 24, 1)])
            labels[-1] = (0xA00 + len(table), "D__end_rodata")
            labels += [(0xA00, "R__start_BTF"), (0xA00 + len(table), "R__stop_BTF")]
        image = make_image(0x1000, extra_symbols=labels, modern_kallsyms=True)
        if trim:
            image[0xA00:0xA00 + len(table)] = table
        for site, instruction in change:
            words[(site - 0x200) // 4] = instruction
        struct.pack_into(f"<{len(words) + 2}I", image, 0x200, *words, BTI, RET)
        values = offsets or ((-8, 0, 8, 0) if width == 4 else (0, 2, 4, 2))
        struct.pack_into({1: "<4B", 2: "<4H", 4: "<4i"}[width], image, 0x800, *values)
        if patch:
            slot, alt = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
            struct.pack_into("<iiHBB", image, slot, patch - slot, alt - slot - 4, 37, 4, 4)
            struct.pack_into("<I", image, alt, NOP)
        return sizes(image)[0x200]

    for word in (0x12000408, 0x92400408, 0x92400508, 0x53114808, 0x531E7C08,
                 0xD3482408, 0xD37EFC08):
        for order in (0, 1, 2):
            for width in (1, 2, 4):
                assert masked(word, width=width, order=order) == 0x3C, hex(word)
        assert masked(word, trim=True) == 0x34
    for word in (0x12000008, 0x12000409, 0x120007E8, 0x121F0408, 0x92000408,
                 0x72000408, 0x93482408, 0x53482408, 0x53202408, 0x53102408,
                 0xD37F0008, 0xD340FC08, 0x92403008, 0x92400528):
        assert masked(word) == 0, hex(word)
    for width in (1, 2, 4):
        assert masked(width=width, end=0x800 + 4 * width - 1) == 0
    for target in (0x20C, 0x210, 0x214, 0x218, 0x21C, 0x220):
        assert masked(change=[(0x204, cbz_w1(0x204, target))]) == 0
    for at in (0x208, 0x20C, 0x210, 0x214, 0x218, 0x21C, 0x220, 0x800):
        assert masked(patch=at) == 0
    assert masked(change=[(0x204, cbz_w1(0x204, 0x208))]) == 0x3C
    assert masked(width=4, offsets=(-8, 0, 8, -32)) == 0
    assert masked(offsets=(0, 2, 4, 6)) == 0
    assert masked(offsets=(0, 2, 2, 0)) == 0
    assert masked(change=[(0x210, 0x91200109)]) == 0

    # Repeat a low-word field at full width with exactly the same input,
    # shift and mask. The input, index and flags all have to survive.
    def extracted(narrow, wide, *changes):
        setup = [(0x204, narrow), (0x208, NOP), (0x218, wide), (0x21C, 0x91200129)]
        return scheduled(change=setup + list(changes))[0x200]

    for narrow, wide in ((0x12001C08, 0x92401C08), (0x53105C08, 0xD3505C08)):
        assert extracted(narrow, wide) == 0x50
        for site, word in ((0x204, narrow ^ 32), (0x204, narrow ^ 1024),
                           (0x204, narrow ^ 0x10000), (0x208, 0x52800000),
                           (0x208, 0xA9410061), (0x208, cbz_w1(0x208, 0x218)),
                           (0x218, 0x92407C08), (0x218, 0xD35E9408),
                           (0x240, branch(0x240, 0x20C))):
            assert extracted(narrow, wide, (site, word)) == 0, (hex(site), hex(word))
        assert extracted(narrow | (8 << 5), wide | (8 << 5)) == 0
        assert extracted(narrow | (9 << 5), wide | (9 << 5)) == 0


def check_boot_extents(sizes):
    # The kallsyms ranges include the literal pool and an EFI body.
    # Keep the early return in the continuation's conditional path.
    link = 0xFFFF800012000000

    def handoff(*, layout="relative", change=None, literal=link + 0x220,
                extra=(), site=None, start="Tstart_kernel"):
        labels = [(0x200, "t__primary_switch"), (0x220, "t__primary_switched"),
                  (0x280, start), (0x290, "tafter_start"), *extra]
        image = make_image(0x1000, layout=layout, extra_symbols=labels)
        struct.pack_into("<5I", image, 0x200, BTI, NOP, 0x58000088, 0x90000000, 0xD61F0100)
        struct.pack_into("<Q", image, 0x218, literal)
        struct.pack_into("<8I", image, 0x220, BTI, 0xB4000040, RET, 0xD280001D,
                         0xD280001E, branch(0x234, 0x280), BTI, RET)
        struct.pack_into("<2I", image, 0x280, BTI, branch(0x284, 0x284))
        if change:
            struct.pack_into("<I", image, *change)
        if site is not None:
            record, code = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
            struct.pack_into("<iiHBB", image, record, site - record, code - (record + 4),
                             37, 4, 4)
            struct.pack_into("<I", image, code, NOP)
        rows = sizes(image)
        return rows.get(0x200), rows.get(0x220)

    for layout in ("relative", "wide-relative", "absolute"):
        assert handoff(layout=layout) == (20, 24)
    # PC-relative offsets alone do not establish a linked base for the literal.
    assert handoff(layout="pc-relative") == (32, 96)
    for options in (dict(literal=0x220), dict(literal=link + 0x224),
                    dict(change=(0x204, RET)), dict(change=(0x204, 0xB4000060)),
                    dict(change=(0x204, branch(0x204, 0x218) | 1 << 31)),
                    dict(change=(0x208, 0x58000048)), dict(change=(0x208, 0x580000A8)),
                    dict(change=(0x208, 0x18000088)), dict(change=(0x208, 0x58000089)),
                    dict(change=(0x20C, 0xB0000000)), dict(change=(0x20C, 0x90000008)),
                    dict(change=(0x210, 0xD63F0100)), dict(change=(0x210, 0xD61F0120)),
                    dict(extra=[(0x200, "tother")]), dict(extra=[(0x220, "tother")]),
                    dict(site=0x208), dict(site=0x218)):
        assert handoff(**options) == (32, 96), options
    for options in (dict(change=(0x224, NOP)), dict(change=(0x224, 0xB4000080)),
                    dict(change=(0x224, 0xB4000060)), dict(change=(0x224, 0xB40000A0)),
                    dict(change=(0x22C, NOP)), dict(change=(0x230, 0xD280003E)),
                    dict(change=(0x234, branch(0x234, 0x284))),
                    dict(change=(0x234, branch(0x234, 0x280) | 1 << 31)),
                    dict(extra=[(0x280, "talias")]), dict(start="Wstart_kernel"),
                    dict(start="Tother"), dict(site=0x22C), dict(site=0x234)):
        assert handoff(**options)[1] != 24, options


def check_selected_trap(sizes):
    # A static key inside the return path can bypass the adjustment.
    # A separate alternative can store its bytes after the final BRK.
    def extent(*, selector=0x208, target=0x210, stored=NOP, guard=None,
               stop=RET, last=0xD42AA240, following=PACIASP, first=BTI,
               suffix=False, hole=0, patch=0x20C, replacement=None,
               mid=add_w0(1), duplicate=False, extra=()):
        table = 0x680
        entry = 0x218 + (4 if suffix else 0) + hole
        labels = [(0x200, "tcheck_bounds"), (entry, "Tafter_trap"),
                  (entry + 12, "Tafter"), *extra]
        if selector is not None:
            stop_table = table + (32 if duplicate else 16)
            labels += [(table, "D__start___jump_table"), (stop_table, "D__stop___jump_table")]
        data = make_image(0x1000, extra_symbols=labels, modern_kallsyms=True)
        if guard is None:
            guard = cbz_w1(0x204, 0x214)
        struct.pack_into("<6I", data, 0x200, first, guard, stored, mid, stop, last)
        struct.pack_into("<3I", data, entry, following, add_w0(2), RET)
        if selector is not None:
            struct.pack_into("<iiq", data, table, selector - table,
                             target - table - 4, 0x800 - table - 8)
            if duplicate:
                second = table + 16
                struct.pack_into("<iiq", data, second, selector - second,
                                 0x220 - second - 4, 0x804 - second - 8)
        if suffix:
            slot = 0x1000 + TABLE_OFFSET
            struct.pack_into("<iiHBB", data, slot, patch - slot, 0x218 - slot - 4, 37, 4, 4)
            struct.pack_into("<I", data, 0x218, add_w0(2) if replacement is None else replacement)
        return sizes(data).get(0x200, 0)

    for suffix in (False, True):
        assert extent(suffix=suffix) == 24
        assert extent(stored=branch(0x208, 0x210), suffix=suffix) == 24
        for options in (dict(guard=NOP), dict(target=0x218), dict(first=NOP),
                        dict(duplicate=True), dict(following=NOP), dict(stop=0), dict(last=0xD4210000),
                        dict(extra=[(0x200, "Talias")]), dict(guard=0x5400008F)):
            assert extent(suffix=suffix, **options) == 0, options
    assert extent(suffix=True, selector=None) == 24
    assert extent(suffix=True, hole=4) == 0
    assert extent(suffix=True, patch=0x204, replacement=NOP) == 0
    assert extent(suffix=True, patch=0x21C, replacement=NOP) == 0
    assert extent(suffix=True, patch=0x200, replacement=NOP) == 0
    assert extent(suffix=True, patch=0x1004, mid=branch(0x20C, 0x218) | 0x80000000) == 0


def check_authenticated_tail(sizes):
    # A matching PAC/AUT pair can end in a direct tail call instead
    # of RET. The word between that branch and the next pad is untyped.
    def tail(*, start=PACIASP, auth=0xD50323BF, target=0x230, gap=0x52345678,
             after=BTI, callee=BTI, extra=(), change=None, patch=None):
        image = kcfi_definitions(public_type=0, extra=extra)
        struct.pack_into("<5I", image, 0x200, start, auth, branch(0x208, target), gap, after)
        struct.pack_into("<I", image, 0x230, callee)
        if change:
            struct.pack_into("<I", image, *change)
        if patch is not None:
            record, dest = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
            struct.pack_into("<iiHBB", image, record, patch - record, dest - record - 4, 37, 4, 4)
            struct.pack_into("<I", image, dest, NOP)
        return sizes(image).get(0x200, 0)

    assert tail() == 12
    assert tail(start=0xD503237F, auth=0xD50323FF, callee=PACIASP) == 12
    for options in (dict(start=BTI), dict(auth=NOP), dict(auth=0xD50323FF),
                    dict(callee=NOP), dict(after=NOP), dict(target=0x210),
                    dict(target=0x20C), dict(target=0x234), dict(target=0x600),
                    dict(change=(0x600, branch(0x600, 0x208))),
                    dict(change=(0x600, cbz_w1(0x600, 0x20C))),
                    dict(change=(0x600, branch(0x600, 0x208) | 0x80000000)),
                    dict(gap=branch(0x20C, 0x230)), dict(gap=0),
                    dict(extra=[(0x200, "talias")]), dict(extra=[(0x210, "Talias")])):
        assert tail(**options) != 12, options
    for at in (0x200, 0x204, 0x208, 0x20C, 0x210, 0x230):
        assert tail(patch=at) != 12, hex(at)


def check_embedded_extents(neverd, folder):
    path, output = folder / "kernel", folder / "bounds.c"
    base = 0x640000
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    jumps, bugs, btf = 0x700, 0x720, 0x800
    strings = b"\0declared\0"
    records = struct.pack("<6I", 0, 13 << 24, 0, 1, 12 << 24, 1)
    types = (struct.pack("<HBBIIIII", 0xEB9F, 1, 0, 24, 0, len(records), len(records),
                         len(strings)) + records + strings)
    symbols = [(0x200, "Tschedule"), (0x210, "tcallee"), (0x21C, "tgap"),
               (0x22C, "toutside"), (0x23C, "tcaller"), (0x260, "ttwo_exits"),
               (0x278, "tbackedge"), (0x288, "tdead_after_call"),
               (0x29C, "tclosed"), (0x2AC, "tguard"), (0x2B8, "tunguarded"),
               (0x2C0, "T__stack_chk_fail"), (0x2D0, "tafter"),
               (0x300, "Tselector"), (0x31C, "tdeclared"), (0x324, "tneighbor"),
               (0x330, "tchecked"), (0x33C, "Tfortify_panic"), (0x344, "tend"),
               (0x350, "tcount_loop"), (0x360, "tloop_done"), (0x370, "ttest_late"),
               (0x388, "twith_replacements"), (0x3A4, "tafter_replacements"),
               (jumps, "D__start___jump_table"), (jumps + 16, "D__stop___jump_table"),
               (bugs, "D__start___bug_table"), (bugs + 8, "D__stop___bug_table"),
               (btf, "D__start_rodata"), (btf, "R__start_BTF"),
               (btf + len(types), "R__stop_BTF"), (btf + len(types), "D__end_rodata")]
    data = make_image(0x1000, version="6.12.0", extra_symbols=symbols,
                      modern_kallsyms=True)
    type_id = 0x1234ABCD
    struct.pack_into("<4I", data, 0x200, BTI, 0x52800020, RET, type_id)
    struct.pack_into("<3I", data, 0x210, BTI, add_w0(1), RET)
    # An early exit leaves unowned bytes. A branch outside the span
    # could also lead to a separately placed continuation.
    struct.pack_into("<4I", data, 0x21C, BTI, RET, NOP, RET)
    struct.pack_into("<4I", data, 0x22C, BTI, cbz_w1(0x230, 0x248), NOP, RET)
    # ldur w16, [x9, #-4]; movk w17, #lo; movk w17, #hi, lsl #16
    # cmp w16, w17; b.eq .+8; brk #0x8229; blr x9
    struct.pack_into("<9I", data, 0x23C, BTI, 0xB85FC130,
                     0x72800011 | (type_id & 0xFFFF) << 5,
                     0x72A00011 | (type_id >> 16) << 5, 0x6B11021F,
                     0x54000040, 0xD4304520, 0xD63F0120, RET)
    struct.pack_into("<6I", data, 0x260, BTI, cbz_w1(0x264, 0x270),
                     add_w0(1), RET, add_w0(2), RET)
    struct.pack_into("<4I", data, 0x278, BTI, cbz_w1(0x27C, 0x284), RET,
                     branch(0x284, 0x27C))
    struct.pack_into("<5I", data, 0x288, BTI, NOP, branch(0x290, 0x2C0) | 0x80000000,
                     NOP, RET)
    struct.pack_into("<4I", data, 0x29C, BTI, add_w0(5), RET, 0x02000000)
    struct.pack_into("<5I", data, 0x2AC, BTI, branch(0x2B0, 0x2C0) | 0x80000000,
                     type_id, add_w0(2), RET)
    struct.pack_into("<2I", data, 0x2C0, BTI, 0xD4210000)
    # A one-word alternative can turn the B into a NOP. Both paths
    # close before an unobserved word preceding a typed entry.
    data[btf:btf + len(types)] = types
    struct.pack_into("<10I", data, 0x300, BTI, branch(0x304, 0x310), add_w0(1),
                     RET, add_w0(2), RET, 0x4A12BC0D, add_w0(3), RET, BTI)
    record = 0x1000 + TABLE_OFFSET
    struct.pack_into("<i", data, record, 0x304 - record)
    # A returning call may target the next entry. A kernel panic cannot
    # lend reachability to instructions after the call.
    struct.pack_into("<9I", data, 0x324, BTI, branch(0x328, 0x330) | 0x80000000,
                     RET, BTI, branch(0x334, 0x33C) | 0x80000000, RET, BTI,
                     0xD4210000, BTI)
    # A two-word loop may be replaced by straight-line instructions.
    # The original branch and the replacement continuation must both fit.
    struct.pack_into("<7I", data, 0x348, RET, type_id, add_w0(1),
                     cbz_w1(0x354, 0x350), add_w0(2), RET, BTI)
    repl = 0x1000 + REPLACEMENT_OFFSET + 80
    struct.pack_into("<II", data, repl, add_w0(4), NOP)
    struct.pack_into("<iiHBB", data, record + 12, 0x350 - (record + 12),
                     repl - (record + 16), 9, 8, 8)
    struct.pack_into("<4I", data, 0x364, 0xD4210000, add_w0(1), RET, BTI)
    struct.pack_into("<iH", data, bugs, 0x364 - bugs, 1)
    # A later conditional is the only edge into the early return path.
    struct.pack_into("<6I", data, 0x374, branch(0x374, 0x380), add_w0(1),
                     RET, cbz_w1(0x380, 0x378), RET, BTI)
    # Two records describe adjacent replacement words between functions.
    struct.pack_into("<7I", data, 0x38C, NOP, add_w0(1), add_w0(2), RET,
                     add_w0(3), add_w0(4), BTI)
    for field, site, storage in ((record + 24, 0x390, 0x39C), (record + 36, 0x394, 0x3A0)):
        struct.pack_into("<iiHBB", data, field, site - field, storage - (field + 4), 8, 4, 4)

    def sizes(image):
        path.write_bytes(image)
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        return {int(r["addr"], 16) - base: r["size"] for r in rows}

    check_boot_extents(sizes)
    check_table_extents(sizes)
    check_split_extents(sizes)
    check_selected_trap(sizes)
    check_authenticated_tail(sizes)
    check_guarded_trap(sizes)
    result = sizes(data)
    assert result[0x200] == result[0x210] == 12, result
    # BRAA x8,x9 and BRAAZ x8 differ from BLRAA x8,x9 and BLRABZ x8.
    for word, size in ((0xD71F0909, 0), (0xD61F091F, 0), (0xD73F0909, 12),
                       (0xD63F0D1F, 12), (0x1234, 0), (0x00010000, 0),
                       (0x02000000, 0), (0x06000000, 0), (0x04BF5020, 12),
                       (0x36000020, 12), (0x36000040, 0), (0x54FFFFE0, 12)):
        transfer = bytearray(data)
        struct.pack_into("<I", transfer, 0x214, word)
        assert sizes(transfer)[0x210] == size, hex(word)
    assert result[0x21C] == result[0x22C] == 0, result
    assert result[0x23C] == 36 and result[0x360] == 16, result
    assert result[0x370] == 24, result
    assert result[0x388] == 20, result
    for at, word in ((record + 44, 0), (0x398, NOP), (0x38C, cbz_w1(0x38C, 0x39C)),
                     (0x38C, branch(0x38C, 0x3A0) | 0x80000000)):
        unproved = bytearray(data)
        struct.pack_into("<I", unproved, at, word)
        assert sizes(unproved)[0x388] == 0, hex(at)
    orphan = bytearray(data)
    struct.pack_into("<II", orphan, 0x37C, branch(0x37C, 0x378), cbz_w1(0x380, 0x374))
    assert sizes(orphan)[0x370] == 0
    for target, expected in ((0x384, 24), (0x388, 0)):
        keyed = bytearray(data)
        struct.pack_into("<I", keyed, 0x378, NOP)
        struct.pack_into("<iiq", keyed, jumps, 0x378 - jumps,
                         target - (jumps + 4), btf - (jumps + 8))
        assert sizes(keyed)[0x370] == expected
    # A fatal or unrecorded BRK cannot establish reachability past it.
    for at in (bugs, bugs + 4):
        stopped = bytearray(data)
        struct.pack_into("<I", stopped, at, 0)
        assert sizes(stopped)[0x360] == 0
    # The KCFI failure path supplies no fallthrough of its own.
    for at in (0x240, 0x24C, 0x250, 0x254, 0x258):
        broken = bytearray(data)
        broken[at] ^= 0x20
        assert sizes(broken)[0x23C] == 0, hex(at)
    assert result[0x260] == 24 and result[0x278] == 16, result
    # An interior BRK owns no fallthrough. The conditional before it
    # reaches the remaining words by a different path.
    trapped = bytearray(data)
    struct.pack_into("<I", trapped, 0x26C, 0xD42AA240)
    assert sizes(trapped)[0x260] == 24
    for at, word in ((0x264, NOP), (0x274, 0xD42AA240), (0x26C, 0xD4400000),
                     (0x26C, 0xD4210000), (0x26C, 0xD43E0000), (0x26C, 0xD4304520)):
        incomplete = bytearray(trapped)
        struct.pack_into("<I", incomplete, at, word)
        assert sizes(incomplete)[0x260] == 0, hex(word)
    assert result[0x288] == 0 and result[0x29C] == 12, result
    assert result[0x2AC] == result[0x2B8] == 8, result
    assert result[0x300] == 24 and result[0x31C] == 8, result
    # A checked type word or a BTF definition independently establishes
    # the next entry. Never take a resumable BRK, an incomplete inline
    # check or an unrelated trap as proof of the previous function end.
    for word, terminal in ((0xD42AA240, True), (0xD4200020, True), (0xD4210000, False),
                           (0xD43E0000, False), (0xD4304520, False), (0xD4400000, False)):
        ending = bytearray(data)
        struct.pack_into("<I", ending, 0x208, word)
        struct.pack_into("<I", ending, 0x314, word)
        measured = sizes(ending)
        assert measured[0x200] == (12 if terminal else 16), (hex(word), measured)
        assert measured[0x300] == (24 if terminal else 28), (hex(word), measured)
    assert result[0x324] == 12 and result[0x330] == 0, result
    assert result[0x350] == 16, result
    for edge in (0x354, repl + 4):
        escaping = bytearray(data)
        struct.pack_into("<I", escaping, edge, cbz_w1(edge, 0x360))
        assert sizes(escaping)[0x350] == 0
    called = bytearray(data)
    struct.pack_into("<I", called, 0x308, branch(0x308, 0x318) | 0x80000000)
    assert sizes(called)[0x300] == 28
    for last in (NOP, RET, branch(0x318, 0x300), cbz_w1(0x318, 0x310),
                 branch(0x318, 0x324) | 0x80000000):
        unproved = bytearray(data)
        struct.pack_into("<I", unproved, 0x318, last)
        assert sizes(unproved)[0x300] == 28
    # A type word can look like B or BL to an unmapped address. It can
    # only be excluded if no execution edge of the owner reaches it.
    for last in (branch(0x318, 0x4000000), branch(0x318, -0x100000) | 0x80000000):
        unmapped = bytearray(data)
        struct.pack_into("<I", unmapped, 0x318, last)
        assert sizes(unmapped)[0x300] == 24
        struct.pack_into("<I", unmapped, 0x310, cbz_w1(0x310, 0x318))
        assert sizes(unmapped)[0x300] == 28
    # The physical NOP has no outgoing branch. Its static key can put
    # one there, so neither a possible gap nor a known ID may hide it.
    for target, owner, size in ((0x318, 0x300, 28), (0x20C, 0x200, 16)):
        patched = bytearray(data)
        struct.pack_into("<I", patched, 0x308, NOP)
        struct.pack_into("<iiq", patched, jumps, 0x308 - jumps,
                         target - (jumps + 4), btf - (jumps + 8))
        assert sizes(patched)[owner] == size
    # Without BTI or an embedded type definition, the checked preamble
    # independently corroborates this text label. The word must be
    # unreachable by fallthrough from the previous function.
    unmarked = bytearray(data)
    struct.pack_into("<I", unmarked, 0x210, add_w0(2))
    assert sizes(unmarked)[0x210] == 12
    for preceding in (NOP, branch(0x208, 0x20C)):
        fallthrough = bytearray(unmarked)
        struct.pack_into("<I", fallthrough, 0x208, preceding)
        assert sizes(fallthrough).get(0x210, 0) == 0
    # A return immediately before a word does not rule out a forward
    # edge into it, even when that word matches a checked identifier.
    for target in (cbz_w1(0x204, 0x20C), branch(0x204, 0x20C), 0x94000002,
                   0x54000041, 0x54000051, 0x37000041, 0xB6000042, 0xB5000044):
        referenced = bytearray(unmarked)
        struct.pack_into("<I", referenced, 0x204, target)
        assert sizes(referenced)[0x200] == 16
    # The high displacement bits of a TBZ are register and size fields
    # for a short compare. Include both directions and both operand forms.
    for word in (0x74C20001, 0x75010001, 0xF4020001, 0xF5010001,
                 0x74428001, 0x7462C001, 0x74E20001, 0xF5C10001):
        for words, size in ((2, 16), (1, 12), (-2, 12)):
            referenced = bytearray(unmarked)
            edge = word | ((words & 0x1FF) << 5)
            struct.pack_into("<I", referenced, 0x204, edge)
            assert sizes(referenced)[0x200] == size, hex(edge)
        # A short compare can also escape from the middle of a body.
        referenced = bytearray(data)
        struct.pack_into("<I", referenced, 0x2A0, word | (3 << 5))
        assert sizes(referenced)[0x29C] == 0, hex(word)
    # Some other opcodes and distant branches have the same low bits.
    # Check the actual destination, including negative displacements.
    for target in (0xD2800042, 0x14004002, 0x94004002, 0x54080041, 0xB5080044,
                   0x17FFC002, 0x34F80041, 0xB6FC0042, 0x54F80051, NOP):
        referenced = bytearray(unmarked)
        struct.pack_into("<I", referenced, 0x204, target)
        assert sizes(referenced)[0x200] == 12, hex(target)
    referenced = bytearray(data)
    struct.pack_into("<I", referenced, 0x2A0, cbz_w1(0x2A0, 0x2A8))
    assert sizes(referenced)[0x29C] == 0
    for action in ("decompile", "fast-decompile"):
        subprocess.run([neverd, action, *opts, "--func=schedule", "-o", str(output)],
                       check=True)
        text = output.read_text()
        assert re.search(r"\bvoid schedule\((?:void)?\)", text), text
        assert not re.search(r"\breturn\s+[^;]", text), text

    # Changing the ID or a MOVK immediate leaves a valid check for
    # another ID. Two landing pads still prove a gap in that case,
    # but cannot prove a type or establish an unmarked entry.
    for at in (0x20C, *range(0x240, 0x25C, 4)):
        invalid = bytearray(data)
        invalid[at] ^= 0x20
        gap = at in (0x20C, 0x244, 0x248)
        assert sizes(invalid)[0x200] == (12 if gap else 16), hex(at)
        invalid = bytearray(unmarked)
        invalid[at] ^= 0x20
        measured = sizes(invalid)
        assert measured[0x200] == 16 and measured.get(0x210, 0) == 0, hex(at)

    # These BTF definitions have equal prototypes but no observer of
    # the preceding word. Its encoding resembles a conditional branch.
    # Two adjacent call landing pads can delimit a complete body even
    # when the next text name has no matching FUNC record. Keep every
    # possible transfer and any word targeted from another interval.
    def single_gap(word=0x52345678, *, public_type=0, change=None, patch=None,
                   **options):
        image = kcfi_definitions(public_type=public_type, **options)
        struct.pack_into("<I", image, 0x20C, word)
        if change:
            struct.pack_into("<I", image, *change)
        if patch is not None:
            record, replacement = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
            struct.pack_into("<iiHBB", image, record, patch - record,
                             replacement - (record + 4), 37, 4, 4)
            struct.pack_into("<I", image, replacement, NOP)
        return sizes(image).get(0x200, 0)

    assert single_gap() == 12
    assert single_gap(private=True) == 12
    for site in (0x200, 0x210):
        assert single_gap(change=(site, 0xD503233F)) == 12
    for site in (0x200, 0x204, 0x20C, 0x210):
        assert single_gap(patch=site) != 12, hex(site)
    for options in (dict(first="Wpublic_one"), dict(first="wpublic_one"),
                    dict(extra=[(0x200, "talias")]), dict(extra=[(0x210, "Talias")]),
                    dict(change=(0x200, NOP)), dict(change=(0x210, NOP)),
                    dict(change=(0x208, NOP)), dict(change=(0x718, 0xD63F0140)),
                    dict(change=(0x204, cbz_w1(0x204, 0x20C))),
                    dict(change=(0x304, branch(0x304, 0x20C))),
                    dict(change=(0x610, branch(0x610, 0x20C) | 0x80000000))):
        assert single_gap(**options) != 12, options
    for word in (0, RET, NOP, 0xD4200000, 0xD4000004, 0xD65F0BFF, 0x36A04917,
                 branch(0x20C, 0x228), branch(0x20C, 0x230) | 0x80000000):
        assert single_gap(word) != 12, hex(word)

    # A reserved branch or exception word needs an independently
    # accepted declaration at the second pad. Keep possible transfers,
    # including short compare branches and authenticated register branches.
    def typed_gap(word=0xD6FEFFFF, **options):
        return single_gap(word, public_type=4, **options)

    for word in (0xD4000004, 0xD6FEFFFF, 0xD7000120):
        assert typed_gap(word) == 12
    for word in (0xD4000001, 0xD4400000, 0xD503233F, 0xD53CD040,
                 0xD61F0120, 0xD63F0120, 0xD65F0BFF, 0xD71F0800,
                 0x74C20081, 0xF5018060, 0x54DAD741, 0x36A04917):
        assert typed_gap(word) != 12, hex(word)
    assert single_gap(0xD6FEFFFF) != 12
    for options in (dict(first="Wpublic_one"), dict(private=True),
                    dict(change=(0x200, NOP)),
                    dict(change=(0x210, NOP)), dict(change=(0x208, NOP)),
                    dict(change=(0x714, NOP)),
                    dict(change=(0x304, branch(0x304, 0x20C))),
                    dict(change=(0x610, branch(0x610, 0x20C) | 0x80000000)),
                    dict(patch=0x200), dict(patch=0x204), dict(patch=0x210)):
        assert typed_gap(**options) != 12, options

    # Authenticated returns with a PC-relative modifier also occupy
    # the immediate branch space.
    for word in (0x5500001F, 0x551FFFFF, 0x5520001F, 0x553FFFFF):
        assert typed_gap(word) != 12, hex(word)
    # Check both length proofs and incoming edges for FEAT_CMPBR.
    # It uses a signed nine-bit displacement in words, so the wider bucket
    # index of an ordinary test-and-branch cannot filter it.
    for word in (0x55034567, 0x56DAD741, 0x57FFFFFF, 0x76004567,
                 0x77FFFFFE, 0xF6123456, 0xF7778899, 0x74C24081,
                 0xF4028001, 0xF402C001, 0x75014001, 0xF501C060,
                 0x74820001, 0x75A10001):
        assert typed_gap(word) == 12, hex(word)
        assert single_gap(word) != 12, hex(word)
    for word in (0x74C20001, 0x75010001, 0xF4020001, 0xF5010001,
                 0x74428001, 0x7462C001, 0x74E20001, 0xF5C10001):
        assert typed_gap(word) != 12, hex(word)
        for site in (0x100, 0x300):
            edge = word | (((0x20C - site) // 4 & 0x1FF) << 5)
            assert typed_gap(0x55034567, change=(site, edge)) != 12, hex(edge)
            assert typed_gap(0x55034567, change=(site, edge + 32)) == 12, hex(edge)

    # One missing call pad can be backed by a BL from an independently
    # closed function. Both entries must be typed, unaliased globals.
    def direct_gap(entry, *, site=0x204, target=None, link=True, word=0x57034567,
                   change=None, patch=None, **options):
        image = kcfi_definitions(**options)
        struct.pack_into("<I", image, 0x23C, word)
        struct.pack_into("<I", image, entry, 0x52800008)  # mov w8, #0
        if site is not None:
            code = branch(site, entry if target is None else target)
            struct.pack_into("<I", image, site, code | (0x80000000 if link else 0))
        if change:
            struct.pack_into("<I", image, *change)
        if patch is not None:
            record, code = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
            struct.pack_into("<iiHBB", image, record, patch - record,
                             code - (record + 4), 37, 4, 4)
            struct.pack_into("<I", image, code, NOP)
        return sizes(image).get(0x230, 0)

    for entry, other in ((0x230, 0x240), (0x240, 0x230)):
        assert direct_gap(entry) == 12
        assert direct_gap(entry, site=0x214) == 12
        for options in (dict(site=None), dict(site=entry + 4), dict(site=0x610),
                        dict(target=other), dict(link=False), dict(word=0x74C20001),
                        dict(change=(other, NOP)), dict(change=(0x200, RET)),
                        dict(change=(0x208, NOP)), dict(change=(0x238, NOP)),
                        dict(change=(0x610, branch(0x610, 0x23C))),
                        dict(second="Wpublic_two"), dict(third="tthird"),
                        dict(public_type=0), dict(extra=[(entry, "Talias")]),
                        dict(patch=0x204), dict(patch=0x234), dict(patch=0x240)):
            assert direct_gap(entry, **options) != 12, (entry, options)

    # A conditional-looking word can separate two independent globals.
    # The second always needs a caller. So does the first when the BTF
    # definitions do not follow each other in text order.
    def ordered_gap(word=0x36A04917, *, first_call=None, last_call=0x204,
                    change=None, patch=None, **options):
        image = kcfi_definitions(**options)
        struct.pack_into("<I", image, 0x23C, word)
        for site, target in ((first_call, 0x230), (last_call, 0x240)):
            if site is not None:
                struct.pack_into("<I", image, site, branch(site, target) | 0x80000000)
        if change:
            struct.pack_into("<I", image, *change)
        if patch is not None:
            record, code = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
            struct.pack_into("<iiHBB", image, record, patch - record,
                             code - (record + 4), 37, 4, 4)
            struct.pack_into("<I", image, code, NOP)
        return sizes(image).get(0x230, 0)

    for op in (0x36A04917, 0x54000481, 0x34000481, 0xF5010481, 0x74C20481):
        assert ordered_gap(op) == 12, hex(op)
        assert ordered_gap(op, between=True) != 12, hex(op)
        assert ordered_gap(op, between=True, first_call=0x214) == 12, hex(op)
        for options in (dict(last_call=None), dict(last_call=0x244), dict(last_call=0x610),
                        dict(last_call=None, first_call=0x214), dict(second="Wpublic_two"),
                        dict(extra=[(0x240, "Talias")]), dict(third="tthird"),
                        dict(change=(0x200, RET)), dict(change=(0x214, NOP), between=True),
                        dict(change=(0x230, NOP)), dict(change=(0x240, NOP)),
                        dict(change=(0x238, NOP)), dict(change=(0x714, NOP)),
                        dict(change=(0x610, branch(0x610, 0x23C))),
                        dict(patch=0x204), dict(patch=0x234), dict(patch=0x240)):
            assert ordered_gap(op, **options) != 12, (hex(op), options)
    # Two independent calls can delimit a local without a FUNC
    # record. Both landing pads and both calls are required.
    def called_gap(word=0x36A04917, **options):
        return ordered_gap(word, third="tlocal_after", **options)

    for word in (0x36A04917, 0x54000481, 0x34000481, 0xD6FEFFFF, 0x15CAFE22):
        assert called_gap(word, first_call=0x214) == 12, hex(word)
        assert called_gap(word) != 12, hex(word)
        for options in (dict(last_call=None), dict(last_call=0x610),
                        dict(change=(0x200, RET)), dict(change=(0x210, RET)),
                        dict(change=(0x230, NOP)), dict(change=(0x240, NOP)),
                        dict(change=(0x238, NOP)), dict(change=(0x714, NOP)),
                        dict(change=(0x610, branch(0x610, 0x23C))),
                        dict(extra=[(0x240, "Talias")]), dict(second="Wpublic_two"),
                        dict(patch=0x204), dict(patch=0x214),
                        dict(patch=0x234), dict(patch=0x240)):
            assert called_gap(word, first_call=0x214, **options) != 12, (word, options)
    for word in (NOP, RET, 0xD4200000, 0xD4000001, 0x5500001F, 0x5400048F,
                 0x3400049F, 0xD538D088, 0xD61F0120, 0xD4000002,
                 cbz_w1(0x23C, 0x238), cbz_w1(0x23C, 0x240),
                 cbz_w1(0x23C, 0x210), branch(0x23C, 0x300),
                 branch(0x23C, 0x400) | 0x80000000):
        assert called_gap(word, first_call=0x214) != 12, hex(word)

    # A unique spelling can have a static FUNC, no representable
    # arguments or no FUNC at all. Cover both ends independently.
    for options in (dict(third="tthird"), dict(second="tpublic_two"),
                    dict(public_type=0), dict(private=True)):
        for word in (0x36A04917, 0x54000481):
            assert ordered_gap(word, first_call=0x214, **options) == 12
            assert ordered_gap(word, **options) != 12
            assert ordered_gap(word, first_call=0x214, last_call=None, **options) != 12
            assert ordered_gap(word, first_call=0x214, change=(0x214, NOP), **options) != 12

    # An unknown patch callback can rewrite a caller, the alleged gap
    # or a landing pad. Its destination does not hold replacement bytes.
    def rewritten(at, length):
        image = kcfi_definitions()
        struct.pack_into("<I", image, 0x204, branch(0x204, 0x240) | 0x80000000)
        struct.pack_into("<I", image, 0x23C, 0x36A04917)
        record = 0x1000 + TABLE_OFFSET
        struct.pack_into("<iiHBB", image, record, at - record, 0x610 - (record + 4),
                         0x8025, length, 0)
        return sizes(image).get(0x230, 0)

    assert rewritten(0x640, 4) == 12
    for at, length in ((0x200, 4), (0x204, 4), (0x200, 8), (0x230, 12),
                       (0x234, 4), (0x23C, 4), (0x240, 4)):
        assert rewritten(at, length) != 12, (at, length)


    def optional_barrier(word=0xD5033F9F, callback=0x600, length=4, replacement=0):
        image = kcfi_definitions(extra=[(0x600, "Talt_cb_patch_nops"), (0x610, "Tafter_patch")])
        struct.pack_into("<4I", image, 0x200, BTI, word,
                         branch(0x208, 0x240) | 0x80000000, RET)
        struct.pack_into("<I", image, 0x23C, 0x36A04917)
        struct.pack_into("<4I", image, 0x600, 0x528403E8, 0x72BAA068, 0xB9000048, RET)
        record = 0x1000 + TABLE_OFFSET
        struct.pack_into("<iiHBB", image, record, 0x204 - record, callback - (record + 4),
                         0x8025, length, replacement)
        return sizes(image).get(0x230, 0)

    assert optional_barrier() == 12
    for options in (dict(word=0xAA0003E8), dict(callback=0x604),
                    dict(word=branch(0x204, 0x640) | 0x80000000),
                    dict(length=8), dict(replacement=4)):
        assert optional_barrier(**options) != 12, options

    # KVM rewrites immediates in the middle of this caller, leaving
    # the call at the same address. A different callback can branch.
    def kvm_gap(name, words, *, omitted=False, duplicate=False, patch=None,
                length=None, replacement=0, dest=0x600):
        call = 0x304 + 4 * len(words)
        extra = [(0x300, "Tcaller"), (call + 8, "Tafter"),
                 (0x600, name), (0x610, "Tafter_patch")]
        if duplicate:
            extra.append((0x620, name))
        image = kcfi_definitions(extra=extra)
        struct.pack_into("<I", image, 0x23C, 0x36A04917)
        struct.pack_into("<I", image, 0x300, BTI)
        for index, word in enumerate(words):
            struct.pack_into("<I", image, 0x304 + 4 * index, word)
        struct.pack_into("<2I", image, call, branch(call, 0x240) | 0x80000000, RET)
        struct.pack_into("<2I", image, call + 8, BTI, RET)
        struct.pack_into("<4I", image, 0x600, BTI, 0xB9000048, NOP, RET)
        if not omitted:
            record = 0x1000 + TABLE_OFFSET
            site = 0x304 if patch is None else patch
            size = 4 * len(words) if length is None else length
            struct.pack_into("<iiHBB", image, record, site - record, dest - (record + 4),
                             0x8001, size, replacement)
        return sizes(image).get(0x230, 0)

    for name, words in (
            ("Tkvm_update_va_mask", [0x92400108, 0x93C80508, 0x91000108,
                                    0x91400108, 0x93C8FD08]),
            ("Tkvm_compute_final_ctr_el0", [0xD2800009, 0xF2A00009, 0xF2C00009, 0xF2E00009])):
        assert kvm_gap(name, words, omitted=True) == 12
        assert kvm_gap(name, words) == 12
        for i in range(len(words)):
            changed = words.copy()
            changed[i] ^= 1
            assert not kvm_gap(name, changed)
        assert not kvm_gap("Tunknown_patch", words)
        assert not kvm_gap("t" + name[1:], words)
        for options in (dict(duplicate=True), dict(patch=0x300), dict(dest=0x604),
                        dict(replacement=4), dict(length=4 * len(words) - 4)):
            assert not kvm_gap(name, words, **options)

    # With one pad, a local followed by a declared global needs a
    # separate, intact call to each address and a plain first instruction.
    def local_first(word=0x36A04917, **options):
        return ordered_gap(word, second="tpublic_two", **options)

    for op in (0x36A04917, 0x54000481, 0xD6FEFFFF):
        for start in (0x230, 0x240):
            head = (start, 0x528000E0)
            assert local_first(op, first_call=0x214, change=head) == 12
            assert local_first(op, change=head) != 12
            for options in (dict(last_call=None), dict(last_call=0x244), dict(patch=0x214),
                            dict(patch=0x204), dict(patch=0x234), dict(patch=0x240),
                            dict(extra=[(start, "Talias")]), dict(third="Wthird"),
                            dict(third="Tuntyped"), dict(third="tthird")):
                assert local_first(op, first_call=0x214, change=head, **options) != 12
            for word in (NOP, RET, branch(start, 0x260)):
                assert local_first(op, first_call=0x214, change=(start, word)) != 12

    # With only one landing pad require two separate, verified calls,
    # even for adjacent declarations. A transfer or NOP cannot supply
    # the ordinary first instruction at the other entry.
    for op in (0x36A04917, 0x54000481, 0x34000481, 0xF5010481, 0x74C20481):
        for addr in (0x230, 0x240):
            head = (addr, 0x528000E0)
            assert ordered_gap(op, first_call=0x214, change=head) == 12
            assert ordered_gap(op, first_call=0x214, change=head, between=True) == 12
            assert ordered_gap(op, change=head) != 12
            for options in (dict(last_call=None), dict(last_call=0x244),
                            dict(patch=0x214), dict(patch=0x204),
                            dict(patch=0x234), dict(patch=0x240),
                            dict(extra=[(addr, "Talias")]), dict(second="Wpublic_two")):
                assert ordered_gap(op, first_call=0x214, change=head, **options) != 12
            for word in (NOP, RET, branch(addr, 0x260)):
                assert ordered_gap(op, first_call=0x214, change=(addr, word)) != 12
    # A direct caller can contain a branch selector away from its
    # entry and call site. Both possible paths must stay in the caller.
    def caller_gap(*, selector=0x214, target=0x21C, alt=False, stored=NOP,
                   stop=RET, entry=0x528000E0, call=0x218, dest=0x240, invoke=True,
                   extra_call=False, op=0x36A04917, head=None, first=None, extra=()):
        table = 0x680
        symbols = [] if alt else [(table, "D__start___jump_table"),
                                  (table + 16, "D__stop___jump_table")]
        image = kcfi_definitions(first=first, extra=[*symbols, *extra])
        # The first caller can be a recovered entry or a patch owner
        # published earlier because its entry has a landing pad.
        struct.pack_into("<4I", image, 0x210, entry, stored, NOP, stop)
        struct.pack_into("<I", image, 0x23C, op)
        if invoke:
            struct.pack_into("<I", image, call, branch(call, dest) | 0x80000000)
        if head:
            struct.pack_into("<I", image, head, 0x528000E0)
        if extra_call:
            struct.pack_into("<I", image, 0x204, branch(0x204, 0x230) | 0x80000000)
        if alt:
            record, code = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
            struct.pack_into("<iiHBB", image, record, selector - record,
                             code - (record + 4), 37, 4, 4)
            struct.pack_into("<I", image, code, branch(code, target))
        else:
            struct.pack_into("<iiq", image, table, selector - table,
                             target - (table + 4), 0x800 - (table + 8))
        return sizes(image).get(0x230, 0)

    assert caller_gap(alt=True, selector=0x218, target=0x210) != 12
    assert caller_gap(alt=True, entry=BTI) == 12
    for options in (dict(first="Wpublic_one"), dict(first="tpublic_one"),
                    dict(first="Tother"), dict(extra=[(0x210, "Talias")]),
                    dict(stop=NOP), dict(target=0x220), dict(invoke=False),
                    dict(selector=0x218, target=0x210)):
        assert caller_gap(alt=True, entry=BTI, **options) != 12, options

    # A target of an earlier alternative can end at a checked preamble.
    # Damage the preamble, the return or the strong declaration.
    def branch_target(*, first=None, change=None):
        image = kcfi_definitions(first=first)
        record, code = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
        struct.pack_into("<iiHBB", image, record, 0x204 - record,
                         code - (record + 4), 37, 4, 4)
        struct.pack_into("<I", image, 0x204, NOP)
        struct.pack_into("<I", image, code, branch(code, 0x210))
        struct.pack_into("<I", image, 0x214, branch(0x214, 0x240) | 0x80000000)
        struct.pack_into("<I", image, 0x23C, 0x36A04917)
        if change:
            struct.pack_into("<I", image, *change)
        return sizes(image).get(0x230, 0)

    assert branch_target() == 12
    assert branch_target(first="Wpublic_one") != 12
    assert branch_target(change=(0x218, NOP)) != 12
    assert branch_target(change=(0x21C, 0x54000040)) != 12
    for alt in (False, True):
        assert caller_gap(alt=alt) == 12
        assert caller_gap(alt=alt, target=0x210) == 12
        assert caller_gap(alt=alt, selector=0x218, call=0x214, target=0x210) == 12
        assert caller_gap(alt=alt, extra_call=True, head=0x240) == 12
        assert caller_gap(alt=alt, head=0x240, op=0x57034567) == 12
        for options in (dict(target=0x220), dict(target=0x20C), dict(target=0x23C),
                        dict(selector=0x210, entry=NOP), dict(stop=NOP), dict(invoke=False),
                        dict(dest=0x230), dict(head=0x240), dict(head=0x230),
                        dict(selector=0x21C, stop=NOP, target=0x210)):
            assert caller_gap(alt=alt, **options) != 12, (alt, options)

    # The alternatives can select either thread pointer. Only the
    # branch evidence is shared. The MRS cannot stand in for a pad.
    def read_gap(at, *, original=0xD538D088, replacement=0xD53CD048,
                 stop=RET, dest=0x240):
        image = kcfi_definitions()
        call = 0x208 if at == 0x204 else 0x204
        struct.pack_into("<4I", image, 0x200, BTI, NOP, NOP, stop)
        struct.pack_into("<I", image, call, branch(call, dest) | 0x80000000)
        struct.pack_into("<I", image, 0x23C, 0x36A04917)
        struct.pack_into("<I", image, at, original)
        record, code = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
        struct.pack_into("<iiHBB", image, record, at - record, code - (record + 4),
                         37, 4, 4)
        struct.pack_into("<I", image, code, replacement)
        return sizes(image).get(0x230, 0)

    for at in (0x204, 0x208, 0x234):
        for reg in (0, 8, 19, 30):
            assert read_gap(at, original=0xD538D080 | reg,
                            replacement=0xD53CD040 | reg) == 12
        for options in (dict(replacement=0xD53CD049), dict(replacement=NOP),
                        dict(original=0xD538D088, replacement=0xD51CD048),
                        dict(original=0xD538D09F, replacement=0xD53CD05F),
                        dict(original=0xD538D089), dict(dest=0x230), dict(stop=NOP)):
            assert read_gap(at, **options) != 12, (hex(at), options)
    for at in (0x200, 0x230, 0x238, 0x23C, 0x240):
        assert read_gap(at) != 12, hex(at)

    # Exclude branches into the body, its limits and other labels,
    # unconditional branches, system instructions and zero-register tests.
    for op in (0x54FFFFC1, 0x54000021, 0x540000A1, 0x74C23FE1, 0xF5010021,
               0xF50100A1, 0x5400048E, 0x5400048F, 0x3400049F, 0x3600049F,
               0xD503201F, 0xD4000001, branch(0x23C, 0x264),
               branch(0x23C, 0x264) | 0x80000000):
        assert ordered_gap(op) != 12, hex(op)

    # Each arm of an interior selector must stay in the proved extent.
    # Try both a checked second declaration and two pads without BTF.
    def selector_gap(typed, target, *, alternative=False, applied=False,
                     change=None, call=False):
        table = 0x680
        labels = [] if alternative else [
            (table, "D__start___jump_table"), (table + 16, "D__stop___jump_table")]
        image = kcfi_definitions(public_type=4 if typed else 0, extra=labels)
        site = 0x204
        struct.pack_into("<I", image, 0x20C, 0x57034567 if typed else 0x52345678)
        struct.pack_into("<I", image, site, branch(site, target) if applied else NOP)
        if alternative:
            record, code = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
            struct.pack_into("<iiHBB", image, record, site - record,
                             code - (record + 4), 37, 4, 4)
            instruction = NOP if applied else branch(code, target)
            struct.pack_into("<I", image, code, instruction | (0x80000000 if call else 0))
        else:
            struct.pack_into("<iiq", image, table, site - table, target - (table + 4),
                             0x800 - (table + 8))
        if change:
            struct.pack_into("<I", image, *change)
        return sizes(image).get(0x200, 0)

    for typed in (False, True):
        for alternative in (False, True):
            for applied in (False, True):
                options = dict(alternative=alternative, applied=applied)
                assert selector_gap(typed, 0x200, **options) == 12, options
                for target in (0x20C, 0x210, 0x224):
                    assert selector_gap(typed, target, **options) != 12, (target, options)
                for change in ((0x200, NOP), (0x208, NOP), (0x210, NOP),
                               (0x610, branch(0x610, 0x20C))):
                    assert selector_gap(typed, 0x200, change=change, **options) != 12, change
        assert selector_gap(typed, 0x230, alternative=True, call=True) != 12

    def repeated(word=0x36A04917, *, change=None, fourth=False, **options):
        image = kcfi_definitions(**options)
        for at in (0x20C, 0x21C, 0x22C):
            struct.pack_into("<I", image, at, word)
        if fourth:
            struct.pack_into("<I", image, 0x23C, word)
        if change:
            struct.pack_into("<I", image, *change)
        return image

    for image in (repeated(), repeated(private=True), repeated(0x54DAD741)):
        measured = sizes(image)
        assert [measured[k] for k in (0x200, 0x210, 0x220)] == [12] * 3, measured
    # A third site waiting for two direct callers is not a declaration.
    # Missing and ambiguous types both defeat the two-global proof.
    # Also reject an alias, a conflicting fourth definition, an open
    # predecessor or a broken inline check.
    for options in (dict(change=(0x22C, RET)), dict(extra=[(0x230, "talias")]),
                    dict(duplicate=True), dict(local_type=None), dict(local_type=6),
                    dict(fourth=True, conflict=True), dict(change=(0x218, NOP)),
                    dict(change=(0x714, NOP))):
        assert sizes(repeated(**options))[0x200] == 0, options
    # Keep direct calls, returns, hints, traps and a jump into a body or
    # to a text label, however often the same instruction appears.
    for word in (RET, NOP, 0xD4200000, 0x94000020, 0x14000020, 0x36FFFFE0, 0x340000A1):
        assert sizes(repeated(word))[0x200] == 0, hex(word)
    # A single incoming edge at the third site removes its evidence
    # for the first two. Include jumps from outside the published text.
    for at, word in ((0x224, cbz_w1(0x224, 0x22C)), (0x304, branch(0x304, 0x22C)),
                     (0x610, branch(0x610, 0x22C) | 0x80000000),
                     (0x380, cbz_w1(0x380, 0x22C))):
        assert sizes(repeated(change=(at, word)))[0x200] == 0, hex(at)

    # Two independently declared globals suffice if there is no other
    # copy at a text boundary, even before filtering ambiguous names.
    def public_pair(*, change=None, at=0x22C, **options):
        image = kcfi_definitions(**options)
        for pos in (0x20C, at):
            struct.pack_into("<I", image, pos, 0x36A04917)
        if change:
            struct.pack_into("<I", image, *change)
        return sizes(image)

    for at in (0x22C, 0x23C):
        pair = public_pair(at=at)
        assert pair[0x200] == pair[at - 12] == 12, pair
    for options in (dict(at=0x23C, conflict=True), dict(second="tpublic_two"),
                    dict(second="Wpublic_two"), dict(extra=[(0x230, "Talias")]),
                    dict(private=True), dict(extra=[(0x450, "Tpublic_two")])):
        assert public_pair(**options)[0x200] == 0, options
    for change in ((0x22C, NOP), (0x234, cbz_w1(0x234, 0x238)),
                   (0x24C, 0x36A04917), (0x224, cbz_w1(0x224, 0x22C)),
                   (0x300, branch(0x300, 0x22C)),
                   (0x304, branch(0x304, 0x22C) | 0x80000000),
                   (0x610, cbz_w1(0x610, 0x20C)), (0x718, 0xD63F0140)):
        assert public_pair(change=change)[0x200] == 0, change

    for target, expected in ((0x22C, 0), (0x224, 12)):
        table = 0x680
        image = repeated(change=(0x244, NOP),
                         extra=[(table, "D__start___jump_table"),
                                (table + 16, "D__stop___jump_table")])
        struct.pack_into("<iiq", image, table, 0x244 - table, target - (table + 4),
                         btf - (table + 8))
        assert sizes(image)[0x200] == expected, hex(target)

    # A selector inside the preceding body is allowed only if both
    # possible paths close before the omitted word.
    for target, expected in ((0x200, 12), (0x20C, 0), (0x210, 0), (0x224, 0)):
        table = 0x680
        image = repeated(change=(0x204, NOP),
                         extra=[(table, "D__start___jump_table"),
                                (table + 16, "D__stop___jump_table")])
        struct.pack_into("<iiq", image, table, 0x204 - table, target - (table + 4),
                         btf - (table + 8))
        assert sizes(image)[0x200] == expected, hex(target)

    # At a one-word alternative, only a direct call to a known entry
    # can share the fallthrough of the stored NOP. Reserve its target.
    for target, expected in ((0x230, 12), (0x234, 16), (0x20C, 16), (0x22C, 16),
                             (0x204, 16), (0x208, 16)):
        image = repeated(change=(0x204, NOP))
        record, replacement = 0x1000 + TABLE_OFFSET, 0x300
        struct.pack_into("<iiHBB", image, record, 0x204 - record,
                         replacement - (record + 4), 17, 4, 4)
        struct.pack_into("<I", image, replacement, branch(replacement, target) | 0x80000000)
        assert sizes(image)[0x200] == expected, hex(target)

    # Only reserved parts of the exception and register-branch groups
    # can provide repeated-gap witnesses. Keep every system operation.
    for word in (0xD4000004, 0xD6FEFFFF, 0xD7000120):
        result = sizes(repeated(word))
        assert all(result[at] == 12 for at in (0x200, 0x210, 0x220)), hex(word)
    for word in (0xD4000001, 0xD4400000, 0xD503233F, 0xD53CD040,
                 0xD61F0120, 0xD63F0120, 0xD65F0BFF, 0xD71F0800):
        assert sizes(repeated(word))[0x200] == 0, hex(word)


def check_syscall_wrapper_tables(neverd, folder):
    path, output = folder / "kernel", folder / "syscalls.c"
    link, base = 0xFFFF800012000000, 0x540000
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    native, compat = "__arm64_sys_example", "__arm64_compat_sys_example"
    jt, table = 0x600, 0x800
    symbols = [(0x200, "T" + native), (0x210, "T" + compat),
               (0x220, "T__arm64_sys_unlisted"), (0x230, "T__arm64_sys_clone.isra.0"),
               (jt, "T__cfi_jt_start"), (jt, "t" + compat + ".cfi_jt"),
               (jt + 8, "T__cfi_jt_end"), (table, "D__start_rodata"),
               (table + 16, "Dcompat_sys_call_table"), (table + 32, "D__end_rodata")]

    def build(*tables):
        data = make_image(0x1000, extra_symbols=symbols + list(tables), modern_kallsyms=True)
        for at in range(0x200, 0x240, 16):
            struct.pack_into("<III", data, at, BTI, 0xD28000E0, RET)
        struct.pack_into("<II", data, jt, BTI, branch(jt + 4, 0x210))
        struct.pack_into("<4Q", data, table, link + 0x200, link + 0x230, link + jt, 0)
        return data

    def parameters(action, name):
        subprocess.run([neverd, action, *opts, "--no-debug", f"--func={name}", "-o", str(output)],
                       check=True)
        text = output.read_text()
        shown = name if action == "fast-decompile" else name.replace(".", "_")
        match = re.search(rf"\b{re.escape(shown)}\(([^)]*)\)", text)
        assert match and "return " in text, text
        return match[1]

    marker = (table, "Dsys_call_table")
    path.write_bytes(build(marker))
    for action in ("decompile", "fast-decompile"):
        for name in (native, compat):
            args = parameters(action, name)
            assert "regs" in args and "," not in args, (action, name, args)
        assert "regs" not in parameters(action, "__arm64_sys_unlisted")
        assert "regs" not in parameters(action, "__arm64_sys_clone.isra.0")

    # An interior pointer, missing table or duplicate bound loses the
    # contract even though the same named function is still present.
    wrong = build(marker)
    struct.pack_into("<Q", wrong, table, link + 0x204)
    for data in (wrong, build(), build(marker, marker)):
        path.write_bytes(data)
        assert "regs" not in parameters("fast-decompile", native)

    # An entry outside the table can have its own BTF prototype. Keep its
    # parameter name instead of assigning the table-specific routine ABI.
    unused = "__arm64_compat_sys_extra"

    def unlisted(*, pointer=4, result=1, anchor=4, table_entry=0x200,
                 duplicate=False, test_input=False, extra=()):
        records = [
            ("long", 1 << 24, 8, 0x01000040),
            ("unsigned long", 1 << 24, 8, 0x40),
            ("pt_regs", 4 << 24 | 1, 8, "pc", 2, 0),
            (0, 2 << 24, 3),
            ("other", 4 << 24 | 1, 8, "pc", 2, 0),
            (0, 2 << 24, 5),
            (0, 10 << 24, 3), (0, 2 << 24, 7),
            (0, 13 << 24 | 1, 1, "regs", anchor),
            (0, 13 << 24 | 1, result, "saved_frame", pointer),
            (native, 12 << 24 | 1, 9), (unused, 12 << 24 | 1, 10)]
        if duplicate:
            records.append((unused, 12 << 24, 10))
        btf = scalar_btf(records)
        labels = [(0x200, "T" + native), (0x220, "T" + unused), (0x240, "tlast"),
                  (table, "D__start_rodata"), marker, (table + 16, "Dtable_end"),
                  (0x820, "R__start_BTF"), (0x820 + len(btf), "R__stop_BTF"),
                  (0xB80, "D__end_rodata"), *extra]
        data = make_image(0x1000, version="6.1.3-android14-1", modern_kallsyms=True,
                          extra_symbols=labels)
        for at in (0x200, 0x220, 0x240):
            struct.pack_into("<III", data, at, BTI, 0xD28000E0, RET)
        if test_input:
            struct.pack_into("<I", data, 0x224, 0xB4000021)  # cbz x1, next
        struct.pack_into("<QQ", data, table, link + table_entry, 0)
        data[0x820:0x820 + len(btf)] = btf
        return data

    for pointer in (4, 8):  # pt_regs * and const pt_regs *
        path.write_bytes(unlisted(pointer=pointer))
        for action in ("decompile", "fast-decompile"):
            args = parameters(action, unused)
            assert "saved_frame" in args and "," not in args, (action, args)
    for data in (unlisted(pointer=6), unlisted(result=2), unlisted(anchor=6),
                 unlisted(table_entry=0x204), unlisted(duplicate=True),
                 unlisted(test_input=True), unlisted(extra=[(0x220, "Talias")])):
        path.write_bytes(data)
        args = parameters("fast-decompile", unused)
        assert "saved_frame" not in args and "regs" not in args, args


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
    if not elf:
        # Only the caller is selected. The final call takes the earlier
        # integer result as a predicate and returns no value of its own.
        subprocess.run([neverd, "fast-decompile", str(path), *options, "--no-debug",
                        f"--func={base + caller:#x}", "-o", str(output)], check=True)
        fast = output.read_text()
        assert re.search(r"(?m)^ +[^;\n]*\bhrtimer_cancel\([^,;\n]+\);", fast), fast
        assert re.search(r"(?m)^ +rcu_note_context_switch\([^,;\n]+\);", fast), fast
        assert re.search(r"\bvoid scheduler_calls\(", fast), fast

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
                queue = "flush_smp_call_function_queue"
                if not elf and version == "unknown":
                    # The landing and text label identify the function even
                    # when no release evidence selects either void prototype.
                    assert not re.search(rf"\bvoid {queue}\(", source), source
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
    entry = start + 0xE0
    names = (("panic", True), ("do_exit", True), ("do_exit_helper", False),
             ("rest_init", True), ("rest_init_helper", False),
             ("_RNvNtCs123_4core9panicking9panic_fmt", True),
             ("_RNvNtCs123_4core9panicking10panic_info", False))
    stops = ("cpu_die", "panic_smp_self_stop", "__kvm_nvhe_hyp_panic",
             "__kvm_nvhe_hyp_panic_bad_stack")
    cases = [(name, terminal, "T") for name, terminal in names]
    cases.extend((name, True, "T") for name in stops)
    cases.append(("cpu_die_early_helper", False, "T"))
    if not elf:
        # A private homonym is a returning callee. Give it a distinct
        # address so its embedded label can be published independently.
        cases.extend([("rest_init", False, "t"), ("do_exit", False, "t")])
        cases.extend((name, False, "t") for name in stops)
    for name, terminal, binding in cases:
        target = start + (0x120 if binding == "T" else 0x300)
        symbols = [(entry, "Ttest_terminal_call"), (target, binding + name)]
        data = make_image(start, contexts=True, version="6.12.0", extra_symbols=symbols)
        body = [BTI, PUSH_LR, branch(entry + 8, target) | 1 << 31]
        tail = [0xFFFFFFFF] if terminal else [0xD28005E0, POP_LR, RET]  # mov x0, #47
        struct.pack_into(f"<{len(body + tail)}I", data, entry, *body, *tail)
        struct.pack_into("<II", data, target, BTI, 0xD61F0200 if terminal else RET)
        path = folder / (binding + name + (".vmlinux" if elf else ".Image"))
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
        if name in stops:
            output = folder / "terminal-fast.c"
            subprocess.run([neverd, "fast-decompile", *opts, "--no-debug",
                            f"--func={base + entry:#x}", "-o", str(output)], check=True)
            text = output.read_text()
            assert "is left out" not in text and "test_terminal_call(" in text, text
            assert bool(re.search(r"\b(?:47|0x2f)\b", text, re.I)) == (not terminal), text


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


def check_kernel_sve_context(neverd, folder):
    """A physical bank has an independent, versioned scalar interface."""
    path, output = folder / "kernel", folder / "sve.c"
    base, start = 0x540000, 0x240

    def listing(name, words, *, version="6.12.0-android16-test", binding="T",
                alias=False, llvm=False, unverified_return=False):
        labels = [(start, binding + name), (start + len(words) * 4, "Tafter_bank")]
        if alias:
            labels.append((start, "tother"))
        image = make_image(0x1000, modern_kallsyms=True, extra_symbols=labels,
                           version=version)
        struct.pack_into(f"<{len(words) + 2}I", image, start, *words, BTI, RET)
        path.write_bytes(image)
        opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
        for mode in ("decompile", "fast-decompile"):
            cmd = [neverd, mode, *opts, "--no-debug", f"--func={base + start:#x}",
                   "-o", str(output)]
            output.unlink(missing_ok=True)
            if unverified_return and mode == "decompile":
                result = subprocess.run(cmd, capture_output=True, text=True)
                assert result.returncode == 1, result
                assert "physical write to Z8-Z15 requires a verified return ABI" in result.stderr, result
                assert not output.exists(), output
                continue
            subprocess.run(cmd, check=True)
            yield output.read_text()
        if llvm:
            yield from kernel_sources(neverd, opts, base + start, output)

    # CBZ X1 skips just the upper clears. TBZ W0,#0 skips WRFFR.
    banks = [0x4EA01C00 | (n << 16) | (n << 5) | n for n in range(32)]
    banks += [0x2518E400 | n for n in range(16)]
    flush = [BTI, 0xB4000421, *banks, 0x36000040, 0x25289000, RET]
    for text in listing("sve_flush_live", flush, llvm=True):
        assert "naked" in text and "wrffr" in text and "pfalse p15" in text, text
        assert re.search(r"\bvoid sve_flush_live\(uint8_t \w+, uint64_t \w+\)", text), text
    for text in listing("sve_flush_live", [BTI, *banks, 0x25289000, RET]):
        assert "void sve_flush_live(void)" in text, text
    for options in ({"binding": "t"}, {"binding": "W"}, {"alias": True}):
        for text in listing("sve_flush_live", flush, **options):
            assert "flush_ffr" not in text and "vq_minus_1" not in text, text
    bad = flush.copy()
    bad[1] = 0xB4000423  # CBZ X3, same target
    for text in listing("sve_flush_live", bad):
        assert "flush_ffr" not in text, text

    def transfer(reg, offset, vector, *, load=False):
        return ((0x85800000 if load else 0xE5800000)
                | (int(vector) << 14) | (((offset >> 3) & 63) << 16)
                | ((offset & 7) << 10) | reg)

    # Save Z0-Z31, P0-P15 and FFR through X0, FPSR and FPCR through X1.
    save = [BTI] + [transfer(n, n - 34, True) for n in range(32)]
    save += [transfer(n, n - 16, False) for n in range(16)]
    save += [0xB4000062, 0x2519F000, 0x14000002, 0x2518E400, 0xE5800000,
             0x85BE0000, 0xD53B4423, 0xB9000023, 0xD53B4403, 0xB9000423, RET]
    for route, text in enumerate(listing("sve_save_state", save, llvm=True)):
        assert "naked" in text and "rdffr" in text, text
        flag = "save_ffr" if route < 2 else r"(?:save_ffr|arg2)"
        assert re.search(rf"\bint32_t {flag}\)", text), text
    for index, change in ((1, 0x400), (-11, 1), (-2, 0x20)):
        bad = save.copy()
        bad[index] ^= change  # wrong vector slot, flag register or status pointer
        for text in listing("sve_save_state", bad):
            assert "save_ffr" not in text and "pfpsr" not in text, text

    # Identical code sets X2 internally. Only a supported Android release
    # can establish whether its guest wrapper takes the unused argument.
    guest = [BTI, 0xD2800022, *save[1:]]
    for version, count in (("6.12.0-android16-test", 3), ("6.6.0-android15-test", 2),
                           ("6.6.0-android16-test", 0), ("6.12.0", 0)):
        for text in listing("__sve_save_state", guest, version=version):
            assert ("sve_pffr" in text) == bool(count), text
            assert ("save_ffr" in text) == (count == 3), text

    # Restore FFR through P0 before loading the predicates. Guest code
    # on the newer releases sets X2 even in a two-argument wrapper.
    vectors = [transfer(n, n - 34, True, load=True) for n in range(32)]
    predicates = [transfer(n, n - 16, False, load=True) for n in range(16)]
    restore = [BTI, 0xD2800022, *vectors, 0xB4000062, 0x85800000, 0x25289000,
               *predicates, 0xB9400023, 0xD51B4423, 0xB9400423, 0xD51B4403, RET]
    for route, text in enumerate(listing("__sve_restore_state", restore, llvm=True)):
        assert "naked" in text and "wrffr" in text, text
        flag = "restore_ffr" if route < 2 else r"(?:restore_ffr|arg2)"
        assert re.search(rf"\bint32_t {flag}\)", text), text
    fixed = [BTI, *vectors, 0x85800000, 0x25289000, *predicates,
             0xB9400022, 0xD51B4422, 0xB9400422, 0xD51B4402, RET]
    for version, words in (("5.10.0-android13-test", fixed),
                           ("5.15.0-android14-test", restore[1:])):
        for text in listing("__kvm_nvhe___sve_restore_state", words, version=version):
            assert "sve_pffr" in text and "fpsr" in text and "restore_ffr" not in text, text
    for options in ({"alias": True}, {"binding": "W"}, {"version": "6.12.0"}):
        for text in listing("__sve_restore_state", restore, **options):
            assert "sve_pffr" not in text and "restore_ffr" not in text, text
    for index, mask in ((1, 32), (34, 1), (-5, 32)):
        bad = restore.copy()
        bad[index] ^= mask  # X2 setup, branch or status pointer
        for text in listing("__sve_restore_state", bad):
            assert "sve_pffr" not in text and "restore_ffr" not in text, text
    # Loading P0 cannot establish a WRFFR from P1. Ordinary C would
    # need a verified physical return. Fast can still show a listing.
    bad = restore.copy()
    bad[36] ^= 32
    for text in listing("__sve_restore_state", bad, unverified_return=True):
        assert "naked" not in text and "sve_pffr" not in text and "restore_ffr" not in text, text


def check_alternatives(neverd):
    with tempfile.TemporaryDirectory() as directory:
        check_kernel_sve_context(neverd, Path(directory))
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
            check_embedded_functions(args.neverd, Path(directory))
            check_embedded_parameters(args.neverd, Path(directory))
            check_kcfi_definitions(args.neverd, Path(directory))
            check_receiver_call(args.neverd, Path(directory))
            check_kernel_entry_prototypes(args.neverd, Path(directory))
            check_initcall_links(args.neverd, Path(directory))
            check_cfi_scalar_groups(args.neverd, Path(directory))
            check_logged_access(args.neverd, Path(directory))
            check_preserved_destination(args.neverd, Path(directory))
            check_embedded_extents(args.neverd, Path(directory))
            check_syscall_wrapper_tables(args.neverd, Path(directory))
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
