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
               boot_entry=None, extra_records=(), total_symbols=None,
               banner_offset=BANNER_OFFSET):
    """Write a flat Image with embedded kallsyms and linked alt_instr records."""
    table_offset = (RECOVERY_TABLE_OFFSET if recovery else
                    CONTEXT_TABLE_OFFSET if contexts else TABLE_OFFSET)
    data = bytearray(start + table_offset + (0x1C0 if recovery else 0xC0))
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
    records.extend(extra_records)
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
        fatal, warning, bugs = start + 0x5D0, start + 0x5E0, start + 0x7C0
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
        adjacent = start + 0x610
        # WARN resumes into BUG. Identical unindexed BRKs can instead be
        # alignment before the following independently named entry.
        words(adjacent, BTI, 0xD4210000, 0xD4210000,
              BTI, 0xD4210000, 0xD4210000, BTI, add_w0(9), RET)
        bug_end = bugs
        for site, flags in ((fatal + 4, 0), (jump_target, 0), (adjacent + 8, 0),
                            (adjacent + 4, 1), (warning + 4, 1)):
            if percpu:
                struct.pack_into("<iiHH", data, bug_end, site - bug_end,
                                 banner_offset - bug_end, 99, flags)
                bug_end += 12
            else:
                struct.pack_into("<iH", data, bug_end, site - bug_end, flags)
                bug_end += 6 if site == warning + 4 else 8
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
                        (adjacent, "Twarn_then_bug"), (adjacent + 12, "Tdebug_padding"),
                        (adjacent + 24, "Tafter_padding"),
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


def kernel_frame_table(table, ranges):
    # CIE with LR = x30, CFA = sp, followed by PC-relative FDEs.
    frames = bytearray.fromhex("10000000 00000000 017a5200 017c1e01 1b0c1f00")
    for addr, size in ranges:
        off = len(frames)
        frames.extend(struct.pack("<IIiII", 16, off + 4,
                                  addr - (table + off + 8), size, 0))
    return frames


def linked_elf(data, start, base, *, merge_table=False, contexts=False,
               extra_symbols=(), frame_ranges=(), rodata=b"", debug_sections=(),
               rodata_name=".rodata"):
    """Map the same instructions in ET_EXEC, with linker bounds and ELF symbols."""
    table = start + (CONTEXT_TABLE_OFFSET if contexts else TABLE_OFFSET)
    text_offset, table_size = 0x1000, (1 if contexts else RECORD_COUNT) * 12
    image = bytearray(text_offset)
    image.extend(data[:table + table_size])
    if rodata:
        image.extend(bytes(-len(image) % 4096))
        ro_at = len(image) - text_offset
        image.extend(rodata)
    frame_at = len(image) - text_offset
    if frame_ranges:
        image.extend(kernel_frame_table(frame_at, frame_ranges))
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
    if rodata:
        section(rodata_name, 1, 3, base + ro_at, text_offset + ro_at,
                len(rodata), align=4096)
    if frame_ranges:
        section(".eh_frame", 1, 2, base + frame_at, text_offset + frame_at,
                mapped_size - frame_at, align=4)
    for name, payload in debug_sections:
        section(name, 1, 0, 0, len(image), len(payload))
        image.extend(payload)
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
        assert (re.search(r"(?m)^extern .*noreturn.*__stack_chk_fail\(", guarded)
                or re.search(r"__stack_chk_fail\(\);\s*__builtin_unreachable\(\);",
                             guarded)), guarded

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
        adjacent = source(0x610, *route)
        assert adjacent.count("brk #0x800") == 2 and "__builtin_unreachable()" in adjacent, adjacent
        padding = source(0x61C, *route)
        assert padding.count("brk #0x800") == 1 and "after_padding" not in padding, padding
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
        hyp = source(0x790, *route)
        assert re.search(r"\bvoid cpu_hyp_reinit\((?:void)?\)", hyp), hyp
        assert "hvc #0x0" in hyp and "__builtin_trap" not in hyp, hyp
        assert hyp.count('"+r"') == 1 and hyp.count('"=r"') == 3, hyp
        void = source(0x7A8, *route)
        assert re.search(r"\bvoid (?:call_void|sub_\w+)\(", void), void
        assert "__builtin_trap" not in void, void

    # An extension that belongs to the callee's W0 write describes the
    # physical carrier, not an operation in the forwarding wrapper.
    routes = ([], ["--llvm"], ["--llvm", "--llvm-opt=O0"])
    for route in routes:
        forward = source(0x768, *route)
        assert re.search(r"\buint32_t\s+(?:forward_version|sub_\w+)\(", forward), forward
        assert "psci_0_2_get_version()" in forward and "__builtin_trap" not in forward, forward

    # ORR X0,X0,#0x100000000 after the same call creates a real wide result.
    wide = bytearray(path.read_bytes())
    struct.pack_into("<3I", wide, start + 0x774, 0xB2600000, POP_LR, RET)
    path.write_bytes(wide)
    for route in routes:
        changed = source(0x768, *route)
        assert re.search(r"\bu?int64_t\s+(?:forward_version|sub_\w+)\(", changed), changed
        assert "psci_0_2_get_version()" in changed and "0x100000000" in changed, changed
        assert "__builtin_trap" not in changed, changed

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


def check_split_host_hvc(neverd, folder):
    """A split HVC stub owns its BR, not the alignment before slot 0."""
    path = folder / "host-hvc.Image"
    base, start, exit_, hvc, vector = 0x731000, 0x2000, 0x800, 0xA14, 0x1000
    slot, stub, offset = vector + 8 * 128, 0x540, 0x1E40
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]

    def cond(pc, dest, test):
        return 0x54000000 | ((((dest - pc) // 4) & 0x7FFFF) << 5) | test

    pool = offset + 32

    def extent(bti, *, inside=False, dirty=False, wrong=False, alternate=False, shifted=False,
               literal=False):
        labels = [(exit_, "T__kvm_nvhe___host_exit"), (hvc, "T__kvm_nvhe___host_hvc"),
                  (vector, "T__kvm_nvhe___kvm_hyp_host_vector"),
                  (stub, "T__kvm_nvhe___kvm_handle_stub_hvc"),
                  (offset, "D__kvm_nvhe_hyp_physvirt_offset"), (offset + 8, "Dafter_offset")]
        data = make_image(start, extra_symbols=labels)
        entry = hvc + 4 * bti
        for pc in range(hvc, vector, 4):
            struct.pack_into("<I", data, pc, NOP)
        struct.pack_into("<I", data, hvc, BTI)
        # The linker can relax adrp/add into nop/adr. The second page
        # supplies the dynamic hyp_physvirt_offset, not a constant callee.
        addr = (NOP, 0x10000005 | (((stub - entry - 24) // 4) & 0x7FFFF) << 5) if bti else (
            0x90000005, 0x910000A5 | (stub << 10))
        load = 0xF94000C6 | (((offset - vector) // 8 + shifted) << 10)
        if literal:
            addr = (0x58000005 | (((pool - entry - 20) // 4) << 5),)
            struct.pack_into("<Q", data, pool, 0xFFFF800012000000 + stub)
        body = (0xA94007E0, NOP, 0xF100101F, cond(entry + 12, exit_, 2), 0x910043FF,
                *addr, 0xB0000006, load, 0x8B0600A5, 0xD61F00A0)
        struct.pack_into(f"<{len(body)}I", data, entry, *body)
        if dirty:
            struct.pack_into("<I", data, vector - 4, RET)
        field = start + TABLE_OFFSET
        stored = start + REPLACEMENT_OFFSET
        struct.pack_into("<i", data, field, entry + 4 - field)
        struct.pack_into("<I", data, stored, branch(stored, exit_ + 4 * wrong))
        if alternate:
            struct.pack_into("<i", data, field + 12, vector - 4 - (field + 12))
        struct.pack_into("<6I", data, slot, 0xA9BF07E0, 0xD53C5200, 0xD35A7C00,
                         0xF100581F, cond(slot + 16, hvc + 4 * inside, 0),
                         branch(slot + 20, exit_))
        path.write_bytes(data)
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        return next((r["size"] for r in rows if int(r["addr"], 16) == base + hvc), None)

    for bti in (False, True):
        assert extent(bti) == 44 + 4 * bti
        target = (f"adr x5, __neverd_aarch64_addr_{base + stub:x}" if bti else
                  f"adrp x5, __neverd_aarch64_page_{base:x}")
        for text in kernel_sources(neverd, opts, base + hvc, folder / "host-hvc.c"):
            for effect in ("naked", "ldp x0, x1, [sp]", "add sp, sp,", "br x5",
                           ".altinstructions", f"__neverd_aarch64_code_{base + exit_:x}",
                           f"adrp x6, __neverd_aarch64_page_{base + vector:x}", target,
                           "ldr x6, [x6", "add x5, x5, x6"):
                assert effect in text, (effect, text)
            assert "__builtin_trap" not in text and "arg8" not in text, text
        for bad in ({"inside": True}, {"dirty": True}, {"wrong": True}, {"alternate": True}):
            assert extent(bti, **bad) != 44 + 4 * bti, bad
    assert extent(True, literal=True) == 44
    for text in kernel_sources(neverd, opts, base + hvc, folder / "host-literal.c"):
        assert f"ldr x5, __neverd_aarch64_addr_{base + pool:x}" in text, text
        assert "br x5" in text and "__builtin_trap" not in text, text
    assert extent(True, shifted=True) == 48
    for text in kernel_sources(neverd, opts, base + hvc, folder / "not-host-hvc.c"):
        assert "naked" not in text, text


def check_guarded_entries(neverd, folder):
    """Static keys and called guard prefixes can enter a shared slow path."""
    path = folder / "guards.Image"
    start, at, caller, first, second, jumps = 0x2200, 0x1060, 0x1100, 0x1140, 0x1180, 0x800
    base = 0x670000
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]

    def entries(bti, *, altered=False, absent=False, independent=False, landing=0):
        site = at + 4 * bti
        slow = site + 12
        labels = [(at, "tstatic_filter"), (site + 64, "Tafter_filter"),
                  (caller, "Tdispatch"), (second + 32, "Tafter_dispatch")]
        if not absent:
            labels += [(jumps, "D__start___jump_table"), (jumps + 16, "D__stop___jump_table")]
        data = make_image(start, extra_symbols=labels)
        struct.pack_into("<iiq", data, jumps, site - jumps, slow - jumps - 4, 0xA00 - jumps - 8)
        struct.pack_into("<I", data, at, BTI)
        # NOP is patched to B slow. Both exits of the slow path jump
        # back into the fast return, not to an adjacent function.
        struct.pack_into("<3I", data, site, NOP, 0x2A1F03E0, RET)
        if landing:
            struct.pack_into("<I", data, slow, landing)
        pac = slow + (4 if landing else 0)
        struct.pack_into("<9I", data, pac, PACIASP, PUSH_LR, 0x910003FD,
                         branch(pac + 12, caller) | 1 << 31, 0x7100041F, POP_LR,
                         AUTIASP, 0x54FFFEC1 if landing else 0x54FFFEE1,  # b.ne site + 4
                         branch(pac + 32, site + (64 if altered else 8)))
        # Anonymous callees: skip the frame on a null pointer.
        struct.pack_into("<6I", data, caller, BTI, PUSH_LR,
                         branch(caller + 8, first) | 1 << 31,
                         branch(caller + 12, second) | 1 << 31, POP_LR, RET)
        struct.pack_into("<5I", data, first, cbz_w1(first, first + 16),
                         PACIASP, ADD, AUTIASP, RET)
        struct.pack_into("<6I", data, second, 0x39400008, cbz_w1(second + 4, second + 20),
                         PACIASP, ADD, AUTIASP, RET)
        if independent:
            struct.pack_into("<4I", data, 0x1300, PUSH_LR, branch(0x1304, first + 4) | 1 << 31,
                             POP_LR, RET)
        path.write_bytes(data)
        return {int(f["addr"], 16) - base: (f["name"], f["size"]) for f in json.loads(
            subprocess.check_output([neverd, "funcs", *opts, "--json"]))}

    for bti in (False, True):
        slow = at + 4 * bti + 12
        got = entries(bti)
        assert got.get(at) == ("static_filter", 48 + 4 * bti), got
        assert {first, second} <= got.keys() and not {first + 4, second + 8, slow} & got.keys(), got
        for text in kernel_sources(neverd, opts, base + at, folder / "guards.c"):
            assert "__jump_table" in text and "__builtin_trap" not in text, text
            assert (text.count("dispatch(") + text.count(f"sub_{base + caller:X}(")) >= 2 and "return " in text, text
        assert slow in entries(bti, altered=True)
        assert slow in entries(bti, absent=True)
        assert first + 4 in entries(bti, independent=True)

    # The patched NOP lands on a jump pad, not a second call entry.
    got = entries(True, landing=0xD503249F)
    assert got.get(at) == ("static_filter", 56), got
    assert at + 16 not in got and at + 20 not in got, got
    for text in kernel_sources(neverd, opts, base + at, folder / "guards.c"):
        assert "__jump_table" in text and "__builtin_trap" not in text, text
        assert (text.count("dispatch(") + text.count(f"sub_{base + caller:X}(")) >= 2 and "return " in text, text
    assert entries(True, landing=BTI).get(at) != ("static_filter", 56)
    assert entries(True, landing=0xD503249F, altered=True).get(at) != ("static_filter", 56)


def check_nvhe_type_words(neverd, folder):
    """A KCFI prefix has evidence at a frame pair and again at an nVHE exit."""
    start, pair, owner, table, base = 0x1000, 0x300, 0x600, 0xA00, 0x980000
    path = folder / "nvhe-types.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    tag = 0x89ABCDEF

    def extent(*, changed=False, missing=False, reached=False, landing=BTI, exit_word=RET,
               label=False, patch=None, first="tfirst", prior=None, prior_exit=RET,
               alternate=False, alias=False, hyp=None, warning=None, ordinary=False):
        frames = bytearray.fromhex("10000000 00000000 017a5200 017c1e01 1b0c1f00")
        for addr, size in [(pair, 16), (pair + 20, 8)]:
            offset = len(frames)
            frames.extend(struct.pack("<IIiII", 16, offset + 4,
                                      addr - (table + offset + 8), size, 0))
        labels = [(pair, first), (pair + 20, "tsecond"), (table, "R__eh_frame_start"),
                  (table + len(frames), "R__eh_frame_end"), (owner, "t__kvm_nvhe_before"),
                  (owner + 20, "T__kvm_nvhe_after"), (owner + 32, "Tother")]
        if alias:
            labels.insert(0, (pair, "Tfirst_alias"))
        if not missing:
            labels.append((pair + 64, "Treport_cfi_failure"))
        if label:
            labels.append((pair + 16, "tinside"))
        if prior:
            labels.append((owner - 16, prior))
        if ordinary:
            labels = [(at, name.replace("__kvm_nvhe_", "asm_")) for at, name in labels]
        if hyp:
            labels = [(at, "t__kvm_nvhe_callback" if at == owner + 20 else name)
                      for at, name in labels]
            labels.extend([(owner - 32, "T__hyp_text_start"),
                           (owner - 4, "T__kvm_nvhe___hyp_section_.hyp.text"),
                           (owner + 64, "T__hyp_text_end"),
                           (0x800, "R__hyp_reloc_begin"), (0x804, "R__hyp_reloc_end")])
        if warning is not None:
            labels.extend([(0x900, "D__start___bug_table"), (0x908, "D__stop___bug_table")])
        data = make_image(start, extra_symbols=labels)
        if prior:
            struct.pack_into("<4I", data, owner - 16, BTI, NOP, prior_exit, tag)
        data[table:table + len(frames)] = frames
        struct.pack_into("<7I", data, pair, BTI, NOP, NOP, RET, tag, BTI, RET)
        # A separate alternative publishes the owner even without an FDE.
        field = start + TABLE_OFFSET
        struct.pack_into("<i", data, field, owner + 4 - field)
        if patch is not None:
            struct.pack_into("<i", data, field + 12, patch - (field + 12))
            struct.pack_into("<I", data, start + REPLACEMENT_OFFSET + 4, NOP)
        if alternate:
            stored = start + REPLACEMENT_OFFSET + 4
            struct.pack_into("<i", data, field + 12, owner + 8 - (field + 12))
            struct.pack_into("<I", data, stored, branch(stored, owner + 16))
        if first != "tfirst":
            struct.pack_into("<I", data, pair + 4, branch(pair + 4, pair + 12))
        struct.pack_into("<8I", data, owner, BTI, branch(owner + 4, owner + 12),
                         cbz_w1(owner + 8, owner + 16) if reached else NOP,
                         exit_word, tag ^ changed, landing, RET, RET)
        if warning is not None:
            struct.pack_into("<iHH", data, 0x900, owner + 12 - 0x900, int(warning), 0)
        if hyp:
            struct.pack_into("<I", data, owner - 4, tag)
            struct.pack_into("<i", data, 0x800, 0x880 - 0x800)
            target = owner + 20
            if hyp == "reloc":
                struct.pack_into("<Q", data, 0x880, 0xFFFF800012000000 + target)
            elif hyp == "address":
                # ADRP X5; ADD X3, X5, #lo12
                struct.pack_into("<II", data, owner + 32, 0x90000005,
                                 0x910000A3 | (target << 10))
            elif hyp == "external":
                struct.pack_into("<I", data, owner + 40, branch(owner + 40, owner + 16))
        path.write_bytes(data)
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        if first != "tfirst":
            expected = [(first[1:], 16)]
            if alias:
                expected.append(("first_alias", 16))
            actual = [(r["name"], r["size"]) for r in rows if int(r["addr"], 16) == base + pair]
            assert sorted(actual) == sorted(expected), actual
        if hyp:
            callbacks = [r["size"] for r in rows if int(r["addr"], 16) == base + target]
            if hyp in ("reloc", "address"):
                assert callbacks == [12], rows
            elif landing != BTI:
                assert not callbacks, rows
        return next(row["size"] for row in rows if int(row["addr"], 16) == base + owner)

    assert extent() == 16
    # Only an independent alternative makes a forward B an entry.
    forward = branch(owner + 20, owner + 28)
    assert extent(landing=forward, patch=owner + 20) == 16
    assert extent(landing=forward) == 20
    # No-return entries with a separate alternative must not be listed
    # again with the uncorrected span to the next kallsyms symbol.
    for name in ("Tdo_exit", "tlocal_cpu_stop"):
        assert extent(patch=pair + 4, first=name) == 16
        assert extent(patch=pair + 4, first=name, alias=True) == 16
    # For a previously unseen type, the same nVHE fragment must have
    # a proven prefix directly before the current function.
    anchor = "t__kvm_nvhe_previous"
    assert extent(prior=anchor, changed=True) == 16
    assert extent(prior=anchor, changed=True, prior_exit=NOP) == 20
    assert extent(prior="Tother_code", changed=True) == 20
    assert extent(prior=anchor, changed=True, alternate=True) == 20
    assert extent(prior=anchor, changed=tag ^ NOP) == 20
    # A recognized section prefix plus an independently referenced handler
    # can prove even an unfamiliar type that happens to decode as a branch.
    for ref in ("reloc", "address"):
        assert extent(hyp=ref, changed=tag ^ 0x17123456, landing=add_w0(2)) == 16
    assert extent(hyp="invalid", changed=True, landing=add_w0(2)) == 20
    assert extent(hyp="external", changed=True) == 20
    assert extent(hyp="typed", changed=tag ^ branch(owner + 16, owner + 8)) == 20
    assert extent(exit_word=0xD4210000, warning=False) == 16
    assert extent(exit_word=0xD4210000, warning=True) == 20
    assert extent(ordinary=True) == 16
    assert extent(ordinary=True, changed=True) == 20
    for bad in ({"changed": True}, {"missing": True}, {"reached": True}, {"landing": NOP},
                {"exit_word": NOP}, {"label": True}, {"patch": pair + 16}, {"patch": owner + 16}):
        assert extent(**bad) == 20, bad

    # The host copy has a frame ending at a KCFI prefix. A separately
    # linked nVHE copy can have the same unreachable switch default, but
    # different ADRP/ADD immediates. Its ABI alone does not prove the size.
    def twin(change=None, *, local_mask=False):
        size = 28
        next_pc = owner + size + 4
        host = "__vgic_v3_init_lrs"
        frames = kernel_frame_table(table, [(pair, size), (pair + size + 4, 8)])
        labels = [(table, "R__eh_frame_start"), (table + len(frames), "R__eh_frame_end"),
                  (pair, "t" + (host if change != "name" else "__vgic_v3_save_state")),
                  (pair + size + 4, "tsecond"), (pair + 64, "Treport_cfi_failure"),
                  (owner - 32, "T__hyp_text_start"),
                  (owner - 4, "T__kvm_nvhe___hyp_section_.hyp.text"),
                  (owner, "t__kvm_nvhe_" + ("reader" if local_mask else host)),
                  (next_pc, "T__kvm_nvhe_after"),
                  (owner + 64, "T__hyp_text_end")]
        data = make_image(start, extra_symbols=labels)
        data[table:table + len(frames)] = frames
        struct.pack_into("<I", data, owner - 4, tag)
        for pc in (pair, owner):
            # AND W8,W0,#15; CMP W8,#15; B.HI to the following prefix.
            address = (0x90000009, 0x91040129) if pc == pair else (0xB0000009, 0x91080129)
            guarded = (0x71003D1F, 0x54000088, *address) if local_mask else (
                *address, 0x71003D1F, 0x54000048)
            struct.pack_into("<10I", data, pc, BTI, 0x12000C08, *guarded, RET, tag, BTI, RET)
        if change == "guard":
            struct.pack_into("<I", data, owner + 4, NOP)
        if change == "register":
            struct.pack_into("<I", data, owner + 12, 0x91080109)
        if change == "comparison":
            struct.pack_into("<I", data, owner + 8, 0x7100391F)
        if change == "polarity":
            struct.pack_into("<I", data, owner + 12, 0x54000089)
        if change == "bypass":
            struct.pack_into("<I", data, owner + 48, branch(owner + 48, owner + 8))
        if change == "tag":
            struct.pack_into("<I", data, owner + size, tag ^ 1)
        if change == "external":
            struct.pack_into("<I", data, owner + 48, branch(owner + 48, owner + size))
        if change == "patch":
            field = start + TABLE_OFFSET
            struct.pack_into("<i", data, field, owner + 4 - field)
        path.write_bytes(data)
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        return [r["size"] for r in rows if int(r["addr"], 16) == base + owner]

    for change in ("guard", "register", "tag", "external", "name", "patch"):
        assert twin(change) == [32], change
    assert twin() == [28]
    for change in ("guard", "comparison", "polarity", "bypass", "tag", "external", "patch"):
        assert twin(change, local_mask=True) == [0], change
    assert twin(local_mask=True) == [28]


def check_pi_local_entries(neverd, folder):
    # PI local functions can lack a frame/prologue. Match the prefixed
    # mapping pair or types independently established between other frames.
    start, base, entry, pair, table = 0x1800, 0x610000, 0x400, 0x600, 0xA00
    path = folder / "typed-pi.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]

    def extent(*, mapped="", known=False, foreign=False, reached=False, patched=False,
               inner=False, alias=False):
        tag, gap = 0x89ABCDEF, entry + 12
        names = [(entry - 12, "t__pi_before"), (entry, "t__pi_probe"),
                 (gap + 4, "t__pi_after")]
        if mapped:
            data = "t__pi_$d" + (".2" if mapped == "numbered" else "")
            code = "t__pi_$x" + (".3" if mapped == "numbered" else "")
            names[1:1] = [(entry, code if not foreign else "tother_$x"),
                          (entry - 4, data), (gap, "t__pi_$x.4" if inner else data)]
            if alias:
                names.append((entry, "tother"))
        frames = kernel_frame_table(table, [(pair, 8), (pair + 12, 8)])
        if known:
            names.extend([(pair, "Tfirst"), (pair + 12, "Tsecond"),
                          (table, "R__eh_frame_start"), (table + len(frames), "R__eh_frame_end"),
                          (pair + 64, "Treport_cfi_failure")])
        data = make_image(start, extra_symbols=names)
        data[table:table + len(frames)] = frames
        struct.pack_into("<5I", data, pair, BTI, RET, tag, BTI, RET)
        struct.pack_into("<8I", data, entry - 12, ADD, RET, tag,
                         cbz_w1(entry, gap if reached else entry + 8), ADD, RET, tag, RET)
        if patched:
            field = start + TABLE_OFFSET
            struct.pack_into("<i", data, field, entry - 4 - field)
        path.write_bytes(data)
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        return next((r["size"] for r in rows if int(r["addr"], 16) == base + entry), 0)

    for valid in ({"mapped": "bare"}, {"mapped": "numbered"}, {"known": True}):
        assert extent(**valid) == 12, valid
    for bad in ({}, {"mapped": "bare", "foreign": True}, {"known": True, "reached": True},
                {"mapped": "numbered", "patched": True}, {"mapped": "bare", "alias": True},
                {"mapped": "numbered", "inner": True}, {"mapped": "bare", "reached": True}):
        assert extent(**bad) == 0, bad


def check_framed_type_suffix(neverd, folder):
    """An assembly leaf has no FDE. A later frame pair proves the next prefix."""
    start, base, leaf, pair, table = 0x1800, 0x610000, 0x400, 0x600, 0xA00
    gap, following = leaf + 16, leaf + 20
    path = folder / "framed-types.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]

    def extent(*, branch_word=False, reached=False, fault=False, patched=False,
               marker=PACIASP, cfi=True):
        tag = cbz_w1(gap, pair) if branch_word else 0x89ABCDEF
        frames = kernel_frame_table(table, [(following, 12), (pair, 8), (pair + 12, 8)])
        names = [(leaf, "T__memset"), (following, "Tframed"), (following + 12, "Tafter"),
                 (pair, "Tproof_first"), (pair + 12, "Tproof_second"),
                 (table, "R__eh_frame_start"), (table + len(frames), "R__eh_frame_end")]
        if cfi:
            names.append((pair + 64, "Treport_cfi_failure"))
        if fault:
            names.extend([(0x800, "R__start___ex_table"), (0x808, "R__stop___ex_table")])
        data = make_image(start, extra_symbols=names)
        data[table:table + len(frames)] = frames
        struct.pack_into("<8I", data, leaf, BTI, 0xB9000001,  # str w1, [x0]
                         cbz_w1(leaf + 8, gap if reached else leaf + 4), RET,
                         tag, marker, AUTIASP, RET)
        struct.pack_into("<5I", data, pair, BTI, RET, tag, BTI, RET)
        if fault:
            struct.pack_into("<ii", data, 0x800, leaf + 4 - 0x800, gap - 0x804)
        if patched:
            field = start + TABLE_OFFSET
            struct.pack_into("<i", data, field, gap - field)
        path.write_bytes(data)
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        return next(row["size"] for row in rows if int(row["addr"], 16) == base + leaf)

    assert extent() == 16
    assert extent(branch_word=True) == 16
    for bad in ({"reached": True}, {"fault": True}, {"patched": True},
                {"marker": NOP}, {"cfi": False}):
        assert extent(**bad) == 20, bad


def check_framed_traps(neverd, folder):
    # A bounds failure can be outlined after RET. The callee signs LR only
    # on the other arm. An inner PAC is not a separate entry in this FDE.
    entry, table, base = 0x400, 0xC00, 0x650000
    path = folder / "trap.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    words = [0x7100801F, 0x540000E2, PACIASP, PUSH_LR, add_w0(1),
             POP_LR, AUTIASP, RET, 0xD42AA240]  # cmp w0,#32; b.hs; ...; brk #0x5512
    size = 4 * len(words)
    for case in ("valid", "anonymous", "selector", "storage", "nested", "missing", "truncated"):
        spans = [(entry, size), (entry + size, 8)]
        labels = [(entry, "Tchecked_value"), (entry + size, "Tnext_value")]
        if case == "anonymous":
            # A weak body with an attested KCFI prefix and no surviving name.
            left, pair = entry - 12, 0x680
            spans.extend([(left, 8), (pair, 8), (pair + 12, 8)])
            labels[0] = (left, "Tprevious")
            labels.extend([(pair, "Tproof_first"), (pair + 12, "Tproof_second"),
                           (pair + 64, "Treport_cfi_failure")])
        if case == "nested":
            spans.append((entry + 8, size - 12))
        elif case == "missing":
            spans.pop(0)
        frames = kernel_frame_table(table, spans)
        if case == "truncated":
            del frames[-4:]
        labels.extend([(table, "R__eh_frame_start"), (table + len(frames), "R__eh_frame_end")])
        data = make_image(0x1800, extra_symbols=labels)
        if case == "anonymous":
            tag = 0xA540670C
            struct.pack_into("<3I", data, left, BTI, RET, tag)
            struct.pack_into("<5I", data, pair, BTI, RET, tag, BTI, RET)
        data[table:table + len(frames)] = frames
        struct.pack_into(f"<{len(words) + 2}I", data, entry, *words, BTI, RET)
        if case in ("selector", "storage"):
            # An unmodelled conditional -> NOP invalidates a walk, but not a
            # matching FDE. Replacement storage inside the FDE contradicts it.
            slot, site = 0x1800 + TABLE_OFFSET, entry + 4
            struct.pack_into("<II", data, entry, BTI, cbz_w1(site, entry + size - 4))
            dest = entry + 16 if case == "storage" else 0x1800 + REPLACEMENT_OFFSET
            struct.pack_into("<iiHBB", data, slot, site - slot, dest - slot - 4, 37, 4, 4)
            struct.pack_into("<I", data, dest, NOP)
        path.write_bytes(data)
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        found = {int(r["addr"], 16) - base: r["size"] for r in rows}
        if case not in ("valid", "anonymous", "selector"):
            assert found.get(entry) != size, (case, found)
            continue
        assert found.get(entry) == size and entry + 8 not in found, found
        if case == "selector":
            continue  # Only the ownership, not the installed code, is established.
        for source in kernel_sources(neverd, opts, base + entry, folder / "trap.c"):
            assert source.count("brk #0x5512") == 1 and "return " in source, source
            assert f"sub_{base + entry + 8:X}" not in source, source


def check_typed_leaf_chain(neverd, folder):
    # Linked weak implementations may keep disjoint FDEs but lose all
    # names to strong definitions elsewhere. The hash is not an entry.
    start, base, left, pair, table = 0x1800, 0x650000, 0x400, 0x680, 0xA00
    one, two, right = left + 12, left + 20, left + 36
    path = folder / "leaves.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]

    def leaves(case):
        tag = 0xA540670C
        ranges = [(left, 8), (one, 4), (two, 12), (right, 8), (pair, 8), (pair + 12, 8)]
        if case == "no-frame":
            ranges.remove((one, 4))
        if case == "overlap":
            ranges.append((two + 4, 8))
        frames = kernel_frame_table(table, ranges)
        names = [(left, "Tprior"), (right, "Tnext"), (pair, "Tproof_first"),
                 (pair + 12, "Tproof_second"), (pair + 64, "Treport_cfi_failure"),
                 (table, "R__eh_frame_start"), (table + len(frames), "R__eh_frame_end")]
        data = make_image(start, extra_symbols=names)
        data[table:table + len(frames)] = frames
        # The interrupt-enable patch changes a register, not the exit.
        struct.pack_into("<11I", data, left,
                         cbz_w1(left, two) if case == "incoming" else BTI, RET,
                         tag, RET, tag if case != "bad-tag" else tag + 1,
                         cbz_w1(two, two + 8) if case == "branch" else 0x52800020,
                         0xD50343FF, RET if case != "open" else NOP, tag, BTI, RET)
        struct.pack_into("<5I", data, pair, BTI, RET, tag, BTI, RET)
        record, repl = start + TABLE_OFFSET, start + REPLACEMENT_OFFSET
        struct.pack_into("<i", data, record, (two - 4 if case == "patched-tag" else two + 4)
                         - record)
        struct.pack_into("<I", data, repl, RET if case == "patched-ret" else 0xD518460A)
        path.write_bytes(data)
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        return {int(r["addr"], 16) - base: r["size"] for r in rows
                if base + left < int(r["addr"], 16) < base + right}

    assert leaves("ok") == {one: 4, two: 12}
    for case in ("no-frame", "overlap", "bad-tag", "open", "incoming", "branch",
                 "patched-tag", "patched-ret"):
        assert not leaves(case), case


def check_jump_return_markers(neverd, folder):
    # Paired PAC/AUT can protect just the result access at the end of a
    # switch. The local result register must survive into the result access.
    start, caller = 0x2000, 0x380
    cases = ("load", "index", "guard", "called", "named", "bad-use",
             "btic", "wrong-join", "other-guard", "bad-key")
    blocks = {name: 0x400 + i * 0x180 for i, name in enumerate(cases)}
    markers = {name: begin + (0x120 if name == "index" else 32) for name, begin in blocks.items()}
    labels = [(begin, f"Touter{i}") for i, begin in enumerate(blocks.values())]
    labels.extend([(caller, "Tcaller"), (markers["named"], "Tinner")])
    data = make_image(start, extra_symbols=labels)
    jump, reg, page = 0xD503249F, 12, 9  # BTI J; use a non-argument temporary

    def write(at, *words):
        struct.pack_into(f"<{len(words)}I", data, at, *words)

    write(caller, BTI, PUSH_LR, branch(caller + 8, markers["called"]) | 1 << 31, POP_LR, RET)
    for name, entry in blocks.items():
        pc = markers[name]
        write(entry, BTI, RET, NOP, RET)
        if name in ("guard", "other-guard"):
            # SUB; CMP; B.HS to an earlier return, then a guarded lookup.
            target = pc + 20 if name == "other-guard" else entry + 12
            guard = 0x54000002 | ((((target - pc + 4) // 4) & 0x7FFFF) << 5)
            write(pc - 16, jump, 0x51002020 | reg, 0x7100641F | reg << 5, guard,
                  PACIASP, 0x90000000 | page, AUTIASP, 0x91000129,
                  0xB860D800 | reg << 16 | page << 5, RET)
        elif name == "index":
            write(pc - 24, jump, 0x52800020 | reg, branch(pc - 16, pc - 4),
                  jump, 0x52800040 | reg, jump, PACIASP, 0x90000000 | page,
                  AUTIASP, 0x91000129, 0x8B001120 | reg << 16, RET)
        else:
            use = reg + 1 if name == "bad-use" else reg
            join = pc + 12 if name == "wrong-join" else pc
            write(pc - 20, jump, 0x91002000 | reg, branch(pc - 12, join),
                  BTI if name == "btic" else jump, 0x91004000 | reg, PACIASP,
                  0xF9400000 | use << 5, 0xD50323FF if name == "bad-key" else AUTIASP, RET)
    path = folder / "jump-return.Image"
    path.write_bytes(data)
    entries = {int(r["addr"], 16) for r in json.loads(subprocess.check_output(
        [neverd, "funcs", str(path), "--loader=binary", "--processor=aarch64", "--json"]))}
    for name, pc in markers.items():
        if name == "btic":
            assert pc - 8 in entries
            continue
        assert (pc in entries) == (name not in ("load", "index", "guard")), name


def check_static_key_join(neverd, folder):
    # Both arms of a static key converge at a shrink-wrapped PAC in an
    # unnamed implementation. Neither a plain B nor a separately callable
    # target is enough evidence to combine two routines.
    start, table, caller = 0x2400, 0x1000, 0x400
    cases = ("join", "landing", "called", "named", "bad-record", "return", "bti")
    blocks = {case: 0x680 + i * 0x80 for i, case in enumerate(cases)}
    targets = {case: at + 20 for case, at in blocks.items()}
    names = [(caller, "Tcaller"), (targets["named"], "Tindependent"),
             (table, "R__start___jump_table"),
             (table + 16 * len(cases), "R__stop___jump_table")]
    data = make_image(start, extra_symbols=names)
    struct.pack_into("<5I", data, caller, BTI, PUSH_LR,
                     branch(caller + 8, targets["called"]) | 1 << 31, POP_LR, RET)
    for i, (case, entry) in enumerate(blocks.items()):
        site, target, record = entry + 8, targets[case], table + 16 * i
        dst = target - 4 if case == "landing" else target
        last = {"return": RET, "landing": 0xD503249F}.get(case, add_w0(7))
        struct.pack_into("<10I", data, entry - 4, RET, BTI, add_w0(3), branch(site, dst),
                         add_w0(5), last,
                         BTI if case == "bti" else PACIASP, add_w0(11), AUTIASP, RET)
        if case == "bad-record":
            dst += 4
        struct.pack_into("<iiq", data, record, site - record, dst - record - 4,
                         table + 0x100 - record - 8)
    path = folder / "static-key-join.Image"
    path.write_bytes(data)
    opts = [str(path), "--loader=binary", "--processor=aarch64"]
    entries = {int(r["addr"], 16) for r in json.loads(subprocess.check_output(
        [neverd, "funcs", *opts, "--json"]))}
    for name, target in targets.items():
        assert (target in entries) == (name not in ("join", "landing")), name
    for name in ("join", "landing"):
        for src in kernel_sources(neverd, opts, blocks[name], folder / "join.c"):
            assert "__jump_table" in src and "__builtin_trap" not in src, src
            assert f"sub_{targets[name]:X}(" not in src and "return " in src, src


def check_btf_markers(neverd, folder):
    # A BTF enumeration can describe the platform instructions themselves.
    # Its PACIASP is an integer, not a prologue after the RET enumerator.
    start, table, caller = 0x2200, 0x1400, 0x1000
    path = folder / "btf.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64"]
    for case in ("valid", "bad-length", "short-record", "invalid-string", "called"):
        names = b"\0end\0sign\0authenticate\0"
        if case == "invalid-string":
            names = names[:-1] + b"X"
        types = struct.pack("<9I", 0, 6 << 24 | 3, 4, 1, RET, 5, PACIASP, 10, AUTIASP)
        length = len(names) - (case == "bad-length")
        header = struct.pack("<HBB5I", 0xEB9F, 1, 0, 24, 0, len(types), len(types), length)
        blob = header + types + names
        end = table + len(blob) + 1 if case == "short-record" else table + len(blob)
        labels = [(caller, "Tcaller"), (table - 32, "R__start_rodata"),
                  (table, "R__start_BTF"), (end, "R__stop_BTF"),
                  (table + 128, "R__end_rodata")]
        data = make_image(start, extra_symbols=labels)
        marker = table + len(header) + 24
        data[table:table + len(blob)] = blob
        if case == "called":
            struct.pack_into("<4I", data, caller, PUSH_LR,
                             branch(caller + 4, marker) | 1 << 31, POP_LR, RET)
        path.write_bytes(data)
        found = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        entries = {int(r["addr"], 16) for r in found}
        assert (marker in entries) == (case != "valid"), (case, entries)


def check_signed_entry_names(neverd, folder):
    # No closed text ahead of the marker and no FDE. A stable signed
    # callee-save pair can corroborate the global name, not a size or ABI.
    start, entry = 0x1800, 0x500
    path = folder / "signed.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", "--json"]
    for case, save, stated in (("frame", PUSH_LR, True), ("x21", 0xA9BE7BF5, True),
                               ("no-lr", 0xA9BF53F3, False), ("caller", 0xA9BF7BE1, False),
                               ("misaligned", 0xA9BFFBF3, False), ("patch", 0xA9BF7BF3, False),
                               ("alias", 0xA9BF7BF3, False), ("local", 0xA9BF7BF3, False),
                               ("scs", PUSH_LR, True), ("scs-other", 0xA9BE7BF5, True),
                               ("scs-base", PUSH_LR, False), ("scs-reg", PUSH_LR, False),
                               ("scs-no-pair", NOP, False), ("scs-no-lr", 0xA9BF53F3, False),
                               ("scs-end", PUSH_LR, False), ("scs-patch", PUSH_LR, False),
                               ("pair-patch", PUSH_LR, False)):
        name = "tsave_state" if case == "local" else "Tsave_state"
        labels = [(entry, name), (entry + 64, "Tnext_state")]
        if case == "alias":
            labels.append((entry, "Tother_state"))
        if case == "scs-end":
            labels.append((entry + 8, "Tseparate"))
        data = make_image(start, extra_symbols=labels)
        if case.startswith("scs") or case == "pair-patch":
            push = PUSH_SCS
            if case == "scs-base":
                push ^= 1 << 5
            if case == "scs-reg":
                push ^= 1
            struct.pack_into("<4I", data, entry, PACIASP, push, save, NOP)
        else:
            struct.pack_into("<3I", data, entry, 0xD503237F, save, NOP)
        if case in ("patch", "scs-patch", "pair-patch"):
            slot, dest = start + TABLE_OFFSET, start + REPLACEMENT_OFFSET
            site = entry + (8 if case == "pair-patch" else 4)
            struct.pack_into("<iiHBB", data, slot, site - slot, dest - slot - 4, 37, 4, 4)
            struct.pack_into("<I", data, dest, NOP)
        path.write_bytes(data)
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts]))
        named = [r for r in rows if int(r["addr"], 16) == entry and r["name_origin"] == "stated"]
        assert bool(named) == stated, (case, named)
        if named:
            assert [(r["name"], r["size"]) for r in named] == [("save_state", 0)], (case, named)


def check_local_markers(neverd, folder):
    """A local PAC and a link-stack push are not independent entry evidence."""
    start, wrap, link, tramp, caller = 0x2200, 0x1010, 0x1040, 0x1080, 0x10C0
    called, other, join, landing = 0x1100, 0x1140, 0x1180, 0x11C0
    real, tail, leaf, storage = 0x1200, 0x1240, 0x1280, start + REPLACEMENT_OFFSET
    table, stub, stray, helper = 0x1300, 0x1340, 0x1440, 0x1450
    hyp, plain, private, target = 0x1380, 0x14A0, 0x14C0, 0x14E0
    unnamed = target + 32
    symbols = [(wrap, "Tshrink"), (link, "Tflush"), (tramp, "Ttrampoline"),
               (caller, "Tcaller"), (called, "Tcalled"), (other, "Tother"),
               (join, "Tjoin"), (landing, "Tlanding"), (real, "Treal"), (tail, "Ttail"),
               (table, "R__start_rodata"), (table + 8, "dlookup"), (stub, "Tstub"),
               (stub + 24, "R__end_rodata"), (hyp, "D__hyp_rodata_start"),
               (hyp + 16, "D__hyp_rodata_end"), (target, "ttarget")]
    path = folder / "markers.Image"
    data = make_image(start, extra_symbols=symbols)

    def write(at, *words):
        struct.pack_into("<" + "I" * len(words), data, at, *words)

    # Conditional fallthrough, two arms joining at PAC, jump-only landing pad.
    write(wrap, cbz_w1(wrap, wrap + 16), PACIASP, ADD, AUTIASP, RET)
    write(join, cbz_w1(join, join + 8), branch(join + 4, join + 20),
          cbz_w1(join + 8, join + 36), 0xD4210000, ADD, PACIASP, ADD, AUTIASP, RET, RET)
    write(landing, RET, 0xD503249F, PACIASP, ADD, AUTIASP, RET)  # BTI j
    write(link, BTI, 0xAA1E03E8, *([0x94000001] * 4), 0xAA0803FE, RET)
    write(tramp, BTI, 0x94000002, 0x14000000, 0xD538203E, RET)
    # A second, independent BL still proves an entry, as do markers
    # after terminated routines in a region with missing local names.
    write(caller, BTI, PUSH_LR, branch(caller + 8, called + 4) | 1 << 31,
          branch(caller + 12, other + 16) | 1 << 31, POP_LR, RET)
    write(called, cbz_w1(called, called + 16), PACIASP, ADD, AUTIASP, RET)
    write(other, BTI, RET, 0, 0, ADD, RET)
    write(other + 32, PACIASP, AUTIASP, RET)
    write(other + 48, BTI, ADD, RET)
    write(real, BTI, 0x94000002, 0x14000000, ADD, RET)
    write(tail, cbz_w1(tail, tail + 8), branch(tail + 4, tail + 12), RET,
          PACIASP, AUTIASP, RET)
    # The replacement is not an entry. A real call from it still
    # targets the same external helper after the kernel installs it.
    write(storage + 16, PACIASP, RET)
    field = start + TABLE_OFFSET + 7 * 12 + 4
    replacement = leaf + 0x40
    # The default record replaces a BL with a NOP. A replacement BL
    # instead needs a fallthrough original, not two competing calls.
    write(start + 0x12C, NOP)
    struct.pack_into("<i", data, field, replacement - field)
    write(replacement, branch(replacement, leaf) | 1 << 31)
    write(leaf, ADD, RET)
    # In a mixed executable mapping a data word can resemble a BL.
    # A labelled trampoline within the same linker bounds is still code.
    write(table + 12, branch(table + 12, stray) | 1 << 31)
    write(stub, BTI, PUSH_LR, branch(stub + 8, helper) | 1 << 31, POP_LR, RET)
    write(stray, ADD, RET)
    write(helper, ADD, RET)
    # BTF, string and hyp constants can also resemble forward CBZ. A
    # genuine conditional edge in mixed text must still constrain a PAC.
    write(table + 16, cbz_w1(table + 16, plain))
    write(hyp + 4, cbz_w1(hyp + 4, private))
    write(stub + 20, cbz_w1(stub + 20, unnamed))
    for at in (plain, private, target, unnamed):
        write(at - 4, RET, PACIASP, ADD, AUTIASP, RET)

    def entries():
        path.write_bytes(data)
        return {int(f["addr"], 16) for f in json.loads(subprocess.check_output(
            [neverd, "funcs", str(path), "--loader=binary", "--processor=aarch64", "--json"]))}

    expected = {link, tramp, caller, called + 4, other, other + 16, other + 32,
                other + 48, real + 12, tail + 12, leaf, helper, plain, private, target}
    local = {wrap + 4, join + 20, landing + 8, tramp + 12, storage + 16, stray, unnamed,
             *range(link + 12, link + 28, 4)}
    active = entries()
    assert expected <= active, sorted(expected - active)
    assert not active.intersection(local), sorted(active.intersection(local))
    # A named entry has independent evidence. Retargeting the CBZ also
    # releases the otherwise identical anonymous PAC after a return.
    write(stub + 20, cbz_w1(stub + 20, target))
    assert {target, unnamed} <= entries()
    # Neither a label alone nor an unmatched signing instruction is
    # enough to override an incoming conditional edge.
    for before, sign, auth, present in ((RET, 0xD503237F, 0xD50323FF, True),
                                        (NOP, PACIASP, AUTIASP, False),
                                        (RET, PACIASP, 0xD50323FF, False)):
        write(target - 4, before, sign, ADD, auth, RET)
        assert (target in entries()) == present, (before, sign, auth)
    for clobber in (0xAA0003FE, 0x2A0003FE, 0xD10043FF):  # MOV X30/W30, arg0; SUB SP, SP, #16
        write(target - 4, RET, PACIASP, clobber, AUTIASP, RET)
        assert target not in entries(), hex(clobber)
    write(target - 4, RET, PACIASP, ADD, AUTIASP, RET)
    # Without kernel metadata, identical bytes retain generic detection.
    struct.pack_into("<I", data, 0x38, 0)
    assert {wrap + 4, link + 12, tramp + 12, stray} <= entries()


def check_replacement_entries(neverd, folder):
    """Use relocated calls and forward tests, never a BL-shaped data word."""
    start, leaf, stored = 0x2200, 0x1280, 0x12C0
    caller, marker = start + 0x120, start + 0x320
    site, field = caller + 12, start + TABLE_OFFSET + 7 * 12 + 4
    other = start + REPLACEMENT_OFFSET + 16
    for case in ("call", "unary", "original", "swap", "reverse", "jump", "end",
                 "data", "rejected", "forward", "nop"):
        data = make_image(start)
        struct.pack_into("<i", data, field, stored - field)
        struct.pack_into("<2I", data, leaf, add_w0(11) if case == "unary" else ADD, RET)
        struct.pack_into("<5I", data, marker - 4, RET, PACIASP, ADD, AUTIASP, RET)
        if case in ("original", "reverse"):
            struct.pack_into("<I", data, site, branch(site, leaf) | 1 << 31)
        elif case == "rejected":
            # This default transfer needs another edge. Its unmodelled
            # replacement must not promote a BL-shaped data word.
            struct.pack_into("<I", data, site, cbz_w1(site, site + 8))
        elif case != "swap":
            struct.pack_into("<I", data, site, NOP)
        target = {"end": stored + 4, "data": other, "reverse": start + 0x180}.get(case, leaf)
        word = {"jump": branch(stored, leaf), "forward": cbz_w1(stored, marker),
                "nop": NOP, "original": NOP}.get(case, branch(stored, target) | 1 << 31)
        struct.pack_into("<I", data, stored, word)
        for elf, base in ((False, 0x570000), (True, 0xFFFFFFC008000000)):
            path = folder / ("replacement.elf" if elf else "replacement.Image")
            image = linked_elf(data, start, base) if elf else data.copy()
            # The raw page also contains kallsyms. Only the original
            # alternative site, not the word past RET, is known code.
            unused = leaf + 0x20
            if not elf and case == "original":
                struct.pack_into("<2I", image, unused, ADD, RET)
                struct.pack_into("<I", image, site + 12, branch(site + 12, unused) | 1 << 31)
            path.write_bytes(image)
            opts = [str(path)]
            if not elf:
                opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
            rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
            entries = {int(r["addr"], 16) - base for r in rows}
            swap = case in ("swap", "reverse")
            calls = swap or case in ("call", "unary", "original")
            assert (leaf in entries) == calls, (case, elf, entries)
            assert (marker in entries) == (case != "forward"), (case, elf, entries)
            assert not {site + 4, stored, stored + 4, other, unused} & entries, (case, elf, entries)
            if swap:
                # The original BL and its replacement have distinct callees
                # but return to the same installed continuation.
                graph = json.loads(subprocess.check_output(
                    [neverd, "cfg", *opts, f"--func={base + caller:#x}", "--json"]))
                starts = {n["id"]: int(n["start"], 16) - base for n in graph["nodes"]}
                edges = {(starts[e["from"]], starts[e["to"]], e["type"]) for e in graph["edges"]}
                assert edges == {(caller, stored, "true"), (caller, site + 4, "false"),
                                 (stored, site + 4, "unconditional")}, graph
            if calls:
                # Selecting only the caller must not drop the leaf's incoming
                # x1, or forward it to an otherwise identical one-input leaf.
                extra = "" if case == "unary" else ", arg1"
                name = f"sub_{base + leaf:X}"
                for src in kernel_sources(neverd, opts, base + caller, folder / "replace.c"):
                    assert "__alternative_applied" in src and "__builtin_trap" not in src, src
                    assert src.count(name + "(") == 2, src
                    assert ("arg1" in src) == bool(extra), src
                    arg = r"(?:\(u?int64_t\))?(?:17|0x11)"
                    if swap:
                        # HighC can materialize the shared argument once.
                        saved = re.search(r"\b(\w+) = (?:17|0x11);", src)
                        if saved:
                            arg = saved[1]
                        assert re.search(rf"return_added\({arg}\)", src), src
                        assert not re.search(r"\b(?:while|continue|return 0)\b", src), src
                    else:
                        assert re.search(r"\breturn (?:17|0x11);", src), src
                    assert re.search(rf"{name}\({arg}{extra}\)", src), src


def check_nvhe_branch_entries(neverd, folder):
    """An nVHE feature test can be the first instruction, before either body."""
    start, callback, table = 0x2200, 0x1000, 0x1200
    static, dynamic, ordinary, outside = 0x1040, 0x1054, 0x1068, 0x107C
    symbols = [(callback, "Talt_cb_patch_nops"),
               (static, "t__kvm_nvhe_local_gate"),
               (dynamic, "T__kvm_nvhe_feature_gate"),
               (ordinary, "t__kvm_nvhe_plain_branch"),
               (outside, "t__kvm_nvhe_external_branch"),
               (outside + 20, "Tnext_body"),
               (table, "D__start___jump_table"),
               (table + 32, "D__stop___jump_table")]
    data = make_image(start, version="6.1.0", extra_symbols=symbols)
    struct.pack_into("<4I", data, callback, 0x528403E8, 0x72BAA068, 0xB9000048, RET)
    for entry in (static, dynamic, ordinary, outside):
        target = entry + (20 if entry == outside else 12)
        struct.pack_into("<5I", data, entry, branch(entry, target), add_w0(3), RET,
                         add_w0(5), RET)
        if entry in (static, outside):
            field = table if entry == static else table + 16
            struct.pack_into("<iiq", data, field, entry - field, target - (field + 4),
                             table + 40 - (field + 8))
    struct.pack_into("<I", data, outside + 20, RET)
    record = start + TABLE_OFFSET + 12
    struct.pack_into("<iiHBB", data, record, dynamic - record, callback - (record + 4),
                     0x801B, 4, 0)
    path = folder / "nvhe-gates.Image"
    path.write_bytes(data)
    opts = [str(path), "--loader=binary", "--processor=aarch64", "--json"]
    funcs = {int(f["addr"], 16): f["size"] for f in json.loads(
        subprocess.check_output([neverd, "funcs", *opts]))}
    for entry in (static, dynamic):
        assert funcs.get(entry) == 20, (entry, funcs.get(entry))
        cfg = json.loads(subprocess.check_output([neverd, "cfg", *opts, f"--func={entry:#x}"]))
        starts = {int(n["start"], 16) for n in cfg["nodes"]}
        assert starts == {entry, entry + 4, entry + 12}, cfg
    assert ordinary not in funcs and outside not in funcs, funcs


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


def check_cfi_destinations(neverd, folder):
    # A CFI slot calls the public destination, not only the entry stub.
    # The first local symbol there is a loop, not the end of the routine.
    start, base = 0x1800, 0x650000
    table, target, inner, after = 0x480, 0x640, 0x644, 0x654
    output = folder / "target.c"
    path = folder / "dest.Image"
    for width in (4, 8):
        labels = [(table, "T__cfi_jt_start"), (table, "Tdest.cfi_jt"),
                  (table + 2 * width, "T__cfi_jt_end"), (target, "Tdest"),
                  (inner, "tagain"), (after, "Tnext")]
        data = make_image(start, extra_symbols=labels)
        slot = table + width - 4
        for i in range(2):
            at = slot + i * width
            if width == 8:
                struct.pack_into("<I", data, at - 4, BTI)
            struct.pack_into("<I", data, at, branch(at, target))
        # Keep the loop observable even when LLVM folds constant trip counts:
        # mov w0,#0; again: ldrb w2,[x1],#1; add w0,w0,#1; cbz w2,again; ret.
        struct.pack_into("<7I", data, target - 4, 1, 0x52800000, 0x38401422, add_w0(1),
                         0x34FFFFC2, RET, RET)
        opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]

        def entries():
            path.write_bytes(data)
            return {int(r["addr"], 16) - base: r for r in json.loads(subprocess.check_output(
                [neverd, "funcs", *opts, "--json"]))}

        selected = entries()
        assert target in selected and selected[target]["name"] == "dest", selected.get(target)
        assert selected[target]["size"] in (0, after - target), selected[target]
        assert inner not in selected
        for text in kernel_sources(neverd, opts, base + target, output):
            assert "dest(" in text and "__builtin_trap" not in text, text
            assert "*(uint8_t *)" in text, text
            assert "return " in text and ("while (" in text or "goto " in text), text
        # Corruption of a later slot must invalidate earlier observations.
        struct.pack_into("<I", data, slot + width, NOP)
        assert target not in entries()
        # A statically well-formed branch that can be replaced at boot
        # also cannot authenticate the run.
        struct.pack_into("<I", data, slot + width, branch(slot + width, target))
        record = start + TABLE_OFFSET
        struct.pack_into("<i", data, record, slot + width - record)
        assert target not in entries()


def check_cfi_inline_storage(neverd, folder):
    # Only straight-line alternatives: these have reserved storage but
    # no selector in the control-transfer index. A CFI slot proves the
    # entry. All the stored bytes must come from this body.
    base, table, target = 0x612000, 0x480, 0x640
    storage = target + 16
    path = folder / "cfi-inline.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    for case in ("owned", "mixed", "shared", "gap", "fallthrough", "unmarked"):
        after = storage + (12 if case == "gap" else 8)
        labels = [(table, "T__cfi_jt_start"), (table, "Tdest.cfi_jt"),
                  (table + 8, "T__cfi_jt_end"), (target, "Tdest"), (after, "Tnext")]
        records = [(target + 8 if case != "mixed" else after + 4, storage + 4, 9, 4),
                   (target + 4, storage, 11, 4)]
        if case == "shared":
            records.append((after + 4, storage, 13, 4))
        data = make_image(0x1800, extra_symbols=labels, extra_records=records)
        struct.pack_into("<II", data, table, branch(table, target), branch(table + 4, target))
        struct.pack_into("<6I", data, target, NOP if case == "unmarked" else BTI,
                         NOP, NOP, NOP if case == "fallthrough" else RET, add_w0(1), add_w0(2))
        struct.pack_into("<3I", data, after, BTI, NOP, RET)
        path.write_bytes(data)
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        sizes = {int(r["addr"], 16) - base: r["size"] for r in rows}
        assert sizes[target] == (storage - target if case == "owned" else 0), (case, sizes)
        assert storage not in sizes and storage + 4 not in sizes, (case, sizes)


def check_cfi_external_storage(neverd, folder):
    # The next run is installed entirely in earlier code. It does not
    # belong to the CFI destination and cannot by itself prove an exit.
    base, table, earlier, target = 0x612000, 0x480, 0x540, 0x640
    path = folder / "cfi-external.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    good = ("signed", "key-b", "branch", "call", "links", "typed-links")
    for case in (*good, "wrong-key", "skip-auth", "shared", "gap", "patched", "unsigned",
                 "early-ret", "into-storage", "wrong-restore", "skipped-word"):
        sign = PACIASP if case != "key-b" else 0xD503237F
        auth = AUTIASP if case not in ("key-b", "wrong-key") else 0xD50323FF
        body = [sign, NOP, add_w0(1), auth, RET]
        if case == "unsigned":
            body[0], body[-2] = BTI, NOP
        elif case in ("branch", "skip-auth", "skipped-word"):
            body[1] = cbz_w1(target + 4, target + (12 if case == "branch" else 16))
            if case == "skipped-word":
                body[1] = cbz_w1(target + 4, target + 12) | 31  # CBZ WZR, unconditional
        elif case == "early-ret":
            body[1] = RET
        elif case in ("links", "typed-links", "wrong-restore"):
            # Save LR in X11, link to the next instruction three times, restore LR.
            restore = 0xAA0C03FE if case == "wrong-restore" else 0xAA0B03FE
            body = [sign, 0xAA1E03EB, *([0x94000001] * 3), restore, auth, RET]
        elif case in ("call", "into-storage"):
            body = [sign, PUSH_LR, branch(target + 8, earlier) | 0x80000000, POP_LR, auth, RET]
        storage = target + len(body) * 4
        if case == "into-storage":
            body[2] = branch(target + 8, storage) | 0x80000000
        after = storage + (12 if case == "gap" else 8)
        labels = [(table, "T__cfi_jt_start"), (table, "Tdest.cfi_jt"),
                  (table + 8, "T__cfi_jt_end"), (earlier, "Tearlier"),
                  (target, "tdest"), (after, "Tnext")]
        records = [(earlier + 4, storage, 9, 4), (earlier + 8, storage + 4, 11, 4)]
        if case == "shared":
            records.append((earlier + 12, storage, 13, 4))
        if case == "patched":
            records[1] = (target + 4, storage + 4, 11, 4)
        btf = b""
        if case == "typed-links":
            btf = scalar_btf([(0, 13 << 24, 0), ("dest", 12 << 24, 1)])
            labels.append((target, "tdest.0123456789abcdef0123456789abcdef"))
            labels += [(0x1000, "D__start_rodata"), (0x1000, "R__start_BTF"),
                       (0x1000 + len(btf), "R__stop_BTF"), (0x1000 + len(btf), "D__end_rodata")]
        data = make_image(0x1800, extra_symbols=labels, extra_records=records)
        data[0x1000:0x1000 + len(btf)] = btf
        struct.pack_into("<II", data, table, branch(table, target), branch(table + 4, target))
        struct.pack_into("<5I", data, earlier, BTI, NOP, NOP, NOP, RET)
        struct.pack_into(f"<{len(body)}I", data, target, *body)
        struct.pack_into("<II", data, storage, add_w0(2), add_w0(3))
        struct.pack_into("<II", data, after, BTI, RET)
        path.write_bytes(data)
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        sizes = {int(r["addr"], 16) - base: r["size"] for r in rows}
        expected = storage - target if case in good else 0
        assert sizes[target] == expected, (case, sizes)
        assert storage not in sizes and storage + 4 not in sizes, (case, sizes)
        if case in ("links", "typed-links", "wrong-restore"):
            for text in kernel_sources(neverd, opts, base + target, folder / "links.c"):
                if case == "wrong-restore":
                    assert "naked" not in text, text
                    continue
                assert "naked" in text and "__builtin_trap" not in text, text
                assert "mov x11, x30" in text and "mov x30, x11" in text, text
                assert text.count("bl .+4") == 3 and "sub_" not in text, text
                if case == "typed-links":
                    assert re.search(r"\bvoid dest\((?:void)?\)", text), text


def check_alternative_tail_storage(neverd, folder):
    # The default B leaves the owner for a separate function. Installing
    # the NOP instead reaches the complete body after the selector.
    base, entry = 0x612000, 0x640
    storage = entry + 20
    path = folder / "tail-storage.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    good = ("forward", "backward", "run", "padded", "checksum")
    for case in (*good, "interior", "unknown", "storage", "gap", "unclosed",
                 "no-pad", "skip", "other-exit", "unbounded", "not-nop",
                 "bad-padding", "fallback-storage", "call-storage",
                 "fallback-call", "indirect-call"):
        fallback = 0x540 if case == "backward" else 0x780
        target = {"interior": fallback + 4, "unknown": fallback + 0x20,
                  "storage": storage}.get(case, fallback)
        after = storage + (8 if case in ("gap", "run") else 4)
        software = [BTI, add_w0(2), NOP if case == "unbounded" else RET]
        if case in ("padded", "bad-padding"):
            padding = NOP if case == "padded" else add_w0(3)
            software = [BTI, cbz_w1(fallback + 4, fallback + 16), RET, padding, RET]
        elif case == "fallback-storage":
            software[1] = branch(fallback + 4, storage)
        elif case == "fallback-call":
            software[1] = branch(fallback + 4, storage) | 0x80000000
        elif case == "checksum":
            software = [BTI, 0xD360FC42, 0x0B020000, RET]  # add the upper half of len
        following = fallback + 4 * len(software)
        names = ("Tcrc32_be", "Tcrc32_be_base") if case == "checksum" else ("Tdispatch", "tsoftware")
        labels = [(entry, names[0]), (after, "Tnext"),
                  (fallback, names[1]), (following, "Tfollowing")]
        records = [(entry + 4, storage + (4 if case in ("run", "gap") else 0), 9, 4)]
        if case == "run":
            labels.append((0x500, "Tearlier"))
            records.append((0x504, storage, 10, 4))
        data = make_image(0x1800, extra_symbols=labels, extra_records=records)
        struct.pack_into("<3I", data, 0x500, BTI, NOP, RET)
        body = [BTI, branch(entry + 4, target), cbz_w1(entry + 8, entry + 16), add_w0(1), RET]
        if case == "no-pad":
            body[0] = NOP
        elif case == "skip":
            body[2] = branch(entry + 8, entry + 16)
        elif case == "other-exit":
            body[2] = cbz_w1(entry + 8, fallback)
        elif case == "call-storage":
            body[3] = branch(entry + 12, storage) | 0x80000000
        elif case == "indirect-call":
            body[3] = 0xD63F0100  # blr x8
        elif case == "checksum":
            body[2:4] = [0x0B020000, add_w0(1)]  # add the low half of len, then one
        elif case == "unclosed":
            body[-1] = NOP
        struct.pack_into("<5I", data, entry, *body)
        struct.pack_into("<2I", data, storage, add_w0(3) if case in ("not-nop", "gap") else NOP, NOP)
        struct.pack_into("<2I", data, after, BTI, RET)
        struct.pack_into(f"<{len(software)}I", data, fallback, *software)
        struct.pack_into("<2I", data, following, BTI, RET)
        path.write_bytes(data)
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        sizes = {int(r["addr"], 16) - base: r["size"] for r in rows}
        assert sizes.get(entry, 0) == (storage - entry if case in good else 0), (case, sizes)
        if case != "gap":
            assert storage not in sizes, (case, sizes)
        if case in good:
            assert sizes[fallback] == following - fallback, (case, sizes)
            assert after - 4 not in sizes, (case, sizes)
        if case == "checksum":
            output = folder / "checksum.c"
            for text in kernel_sources(neverd, opts, base + entry, output):
                assert "__alternative_applied" in text and "__builtin_trap" not in text, text
                for name in ("crc32_be", "crc32_be_base"):
                    assert re.search(rf"\buint32_t\s+{name}\(uint32_t(?:\s+\w+)?,\s*"
                                     r"uint8_t\s*\*(?:\s*\w+)?,\s*uint64_t(?:\s+\w+)?\)", text), text


def check_named_inline_storage(neverd, folder):
    # A non-control record doesn't publish its owner by itself. Require
    # the same entry and exit evidence for a fresh name and a typed name.
    start, base, target = 0x1800, 0x905000, 0x710
    storage, after, helper = target + 16, target + 20, target + 40
    path = folder / "named-inline.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    for case in ("typed", "local", "terminal", "returning", "bad", "padding", "break"):
        typed = case == "typed"
        name = "Tkernel_neon_end" if typed else "tworker"
        callee = "T__stack_chk_fail" if case == "terminal" else "Thelper"
        records = [(target + 4, storage, 9, 4)]
        if case == "bad":
            records.append((target + 8, after + 12, 11, 2))
        labels = [(target, name), (after, "Tnext"), (helper, callee)]
        data = make_image(start, extra_symbols=labels, extra_records=records,
                          symbol_prefixes=("Tkernel_neon_", "T__stack_chk_"))
        end = RET
        if case in ("terminal", "returning"):
            end = branch(target + 12, helper) | 0x80000000
        elif case == "padding":
            end = 0
        elif case == "break":
            end = 0xD4210000  # BUG immediate without an attested fatal site
        struct.pack_into("<7I", data, target, BTI, NOP, add_w0(1), end, add_w0(2), BTI, RET)
        struct.pack_into("<2I", data, helper, BTI, 0xD4200020 if case == "terminal" else RET)
        path.write_bytes(data)
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        entries = {int(r["addr"], 16) - base: r for r in rows}
        if case in ("typed", "local", "terminal"):
            assert entries[target]["name"] == name[1:], (case, entries.get(target))
            assert entries[target]["size"] == storage - target, (case, entries.get(target))
        else:
            assert not entries.get(target, {}).get("size"), (case, entries.get(target))
        assert storage not in entries, (case, entries.get(storage))


def check_cfi_landing(neverd, folder):
    # Selecting a CFI slot by itself must not splice the address-taken
    # destination into the slot. In particular, a dispatch in the body has
    # to be proved with that body's entry, not the slot, as its root.
    path = folder / "slot.Image"
    output = folder / "slot.c"
    base, table, body = 0x750000, 0x680, 0x420
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    for width, marker, kind in ((8, BTI, "t"), (8, PACIASP, "T"), (4, None, "t")):
        labels = [(table, "T__cfi_jt_start"), (table, "Tsum.cfi_jt"),
                  (table + width, "Tother.cfi_jt"), (table + 2 * width, "T__cfi_jt_end"),
                  (body, kind + "sum"), (body + 0x20, "Tnext")]
        # The first function may also carry section markers, without
        # having an unwind record. Only the actual text alias names it.
        if marker == BTI:
            labels[:0] = [(body, "tefi_header_end"), (body, "T_stext"),
                          (body, "T__irqentry_text_start")]
        elif marker == PACIASP:
            labels[:0] = [(body, "T_einittext"), (body, "T__exittext_begin")]
        raw = make_image(0x1800, extra_symbols=labels)
        # add x0,x0,x1; ret. Only the *callee* owns the addition.
        code = ([marker] if marker else []) + [0x8B010000]
        if marker == PACIASP:
            code.append(AUTIASP)
        code.append(RET)
        struct.pack_into(f"<{len(code)}I", raw, body, *code)
        for at in (table, table + width):
            if width == 8:
                struct.pack_into("<I", raw, at, BTI)
            pc = at + width - 4
            struct.pack_into("<I", raw, pc, branch(pc, body))
        path.write_bytes(raw)
        for text in kernel_sources(neverd, opts, base + table, output):
            assert "__builtin_trap" not in text, text
            assert re.search(r"(?m)^ +return [^;]*\bsum\(.+,.+\);", text), text
            assert not re.search(r"(?m)^ +return [^;]+ \+ ", text), text
        for text in kernel_sources(neverd, opts, base + body, output):
            assert "__builtin_trap" not in text, text
            assert re.search(r"(?m)^ +return [^;]+ \+ ", text), text


def check_boot_relocation_context(neverd, folder):
    """The early head.S relocator carries slide state across invocations."""
    start = 0x740
    # X23 is the new slide, X24 the last slide applied to packed entries.
    # SUB; CBZ +12; MOV X24,X23; STR X14,[X12,X23]; RET.
    old = (BTI, 0x92C007EB, 0x8B17016B, 0xCB1802EF, 0xB400006F,
           0xAA1703F8, 0xF837698E, RET)
    end = start + 4 * len(old)
    bodies = [(start, "__relocate_kernel", old),
              (end, "__pi_relocate_kernel", (BTI, 0x8B010000, RET)),
              (end + 12, "after_relocator", (BTI, RET))]
    output = folder / "boot-relocation.c"
    for opts, base in kernel_body_pairs(folder, "boot-relocation", bodies):
        for text in kernel_sources(neverd, opts, base + start, output):
            assert "naked" in text and "__builtin_trap" not in text, text
            assert "sub x15, x23, x24" in text and "cbz x15, .+12" in text, text
            assert "mov x24, x23" in text and "str x14, [x12, x23]" in text, text
            assert "add x0, x0, x1" not in text, text
        # The position-independent C replacement is not the old assembly entry.
        for text in kernel_sources(neverd, opts, base + end, output):
            assert "naked" not in text and "__builtin_trap" not in text, text
            assert "return " in text and "+" in text, text


def check_saved_boot_link(neverd, folder):
    """Boot code uses private register inputs before it has a C stack."""
    path, output = folder / "boot-link.Image", folder / "boot-link.c"
    base, start, entry = 0x650000, 0x1800, 0x420
    opts = [str(path), "--loader=binary", "--processor=aarch64",
            f"--load-base={base:#x}"]

    def sources(reg, *, clobber=False, jump=False, callee_write=False,
                patch_write=False, second_entry=False, replace_lr=False):
        # This private helper has no FDE. The alternate spelling of the
        # CTR value is a load from a kernel variable, not another entry.
        helper = entry - 12
        replacement = start + REPLACEMENT_OFFSET + 80
        words = [0xAA1E03E0 | reg, 0x90000026]  # save LR; ADRP past BSS
        if reg == 28:
            words.insert(0, BTI)
        call = entry + 4 * len(words)
        # ADD X5, X5, X23; CBNZ X19, .+8. Both inputs survive the BL.
        words.extend([branch(call, helper) | 0x80000000, 0x8B1700A5, 0xB5000053,
                      (0x2A0203E0 | reg) if clobber else NOP,
                      (0xD61F0000 if jump else 0xD65F0000) | (reg << 5)])
        labels = [(entry, "tbuild_mapping"), (entry + 4 * len(words), "Tnext"),
                  (helper, "tflush_mapping")]
        if second_entry:
            labels.append((call + 4, "Tother_entry"))
        records = [] if replace_lr else [(helper, replacement, 9, 8)]
        raw = make_image(start, extra_symbols=labels, extra_records=records)
        struct.pack_into(f"<{len(words)}I", raw, entry, *words)
        if replace_lr:
            # One path returns to BL; the other redirects it via W30.
            struct.pack_into("<3I", raw, helper, cbz_w1(helper, helper + 8),
                             0x2A0203FE, RET)
        else:
            # MRS X3,CTR_EL0; NOP -> ADRP X3; LDR X3,[X3,#8]
            struct.pack_into("<3I", raw, helper, 0xD53B0020 | (reg if callee_write else 3),
                             NOP, RET)
            struct.pack_into("<2I", raw, replacement, 0x90000003,
                             0xF9400460 | (reg if patch_write else 3))
        path.write_bytes(raw)
        yield from kernel_sources(neverd, opts, base + entry, output)

    # One clobbering edge or either spelling of the callee invalidates the
    # link proof. Neither a BR nor a second entry proves a return.
    for change in (dict(clobber=True), dict(jump=True), dict(callee_write=True),
                   dict(patch_write=True), dict(second_entry=True), dict(replace_lr=True)):
        for text in sources(28, **change):
            assert "naked" not in text and "indirect targets not proved" in text, text

    for reg in (20, 28):
        for text in sources(reg):
            assert "naked" in text and "__builtin_trap" not in text, text
            assert f"mov x{reg}, x30" in text and f"ret x{reg}" in text, text
            assert re.search(r"bl __neverd_aarch64_code_.*add x5, x5, x23", text, re.S), text
            assert "cbnz x19, .+8" in text, text
            assert "adrp x6, __neverd_aarch64_page_" in text, text

    # Apply an unrelated ADD X5, X5, X22 over the last NOP in the saved
    # project. The unpatched proof must not be reused after an edit.
    original = path.read_bytes()
    site = entry + 24
    assert struct.unpack_from("<I", original, site) == (NOP,)
    add = struct.pack("<I", 0x8B1600A5).hex()
    subprocess.run([neverd, "patch-bytes", str(path), f"--address={base + site:#x}",
                    f"--bytes={add}", "--apply"], check=True)
    for text in kernel_sources(neverd, opts, base + entry, output):
        assert "naked" not in text and "indirect targets not proved" in text, text
    assert path.read_bytes() == original


def check_cfi_format_callers(neverd, folder):
    """Several calls through one slot have different anonymous tails."""
    base, start, slot, log, fn, ro = 0xFFFFFFC004000000, 0x1000, 0x600, 0x540, 0x800, 0x2000
    data, blob = make_image(start, version="5.15.0"), bytearray(256)
    labels = [("__cfi_jt_start", 0x10, 1, slot, 0), ("__cfi_jt_end", 0x10, 1, slot + 12, 0),
              ("__start_rodata", 0x10, 5, ro, 0), ("__end_rodata", 0x10, 5, ro + 256, 0),
              ("__start_ro_after_init", 0x10, 5, ro + 192, 0),
              ("__end_ro_after_init", 0x10, 5, ro + 224, 0)]
    for i, name in enumerate(("printk", "first", "second")):
        at, dest = slot + 4 * i, log + 32 * i
        labels.extend([(name, 0x12, 1, dest, 8), (name + ".cfi_jt", 2, 1, at, 4)])
        struct.pack_into("<I", data, at, branch(at, dest))
        struct.pack_into("<2I", data, dest, 0x2A0103E0, RET)  # MOV W0,W1
    # W1 and [SP] are scratch at the first call. The same [SP,#8] store
    # is a local after eight varargs and an argument after nine.
    words = [PUSH_LR, 0xD10043FF]  # SUB SP,SP,#16
    for i, count in enumerate((0, 1, 8, 9)):
        at = 8 + i * 44
        message = b"\x014value" + b" %d" * count + b"\n\0"
        blob[at:at + len(message)] = message
        words.append(0x10000000 | (ro + at - (fn + 4 * len(words))) << 3)  # ADR X0,fmt
        words.extend(0x52800000 | (40 + k) << 5 | k for k in range(1, min(8, count or 1) + 1))
        if count == 0:
            words.extend((0x52800EA9, 0xF90003E9))  # MOV W9,#117; STR X9,[SP]
        if count == 9:
            words.append(0x52B00001)  # MOV W1,#0x80000000; the body returns W1
        if count >= 8:
            words.extend((0xB90003E8, 0x52800EA9, 0xF90007E9))  # [SP]=W8; [SP,#8]=X9
        words.append(branch(fn + 4 * len(words), slot) | 1 << 31)
    words.extend((0x910043FF, POP_LR, 0xD360FC00, RET))  # LSR X0,X0,#32
    labels.append(("log_sequence", 0x12, 1, fn, 4 * len(words)))
    struct.pack_into(f"<{len(words)}I", data, fn, *words)
    path, output = folder / "log-slot.elf", folder / "log-slot.c"
    path.write_bytes(linked_elf(data, start, base, rodata=blob, extra_symbols=labels))
    sources = list(kernel_sources(neverd, [str(path)], base + fn, output))
    subprocess.run([neverd, "decompile", str(path), f"--func={base + fn:#x}", "--callees",
                    "-o", str(output)], check=True)
    sources.append(output.read_text())
    assert "naked" in sources[-1], sources[-1]
    for src in sources:
        calls = re.findall(r"(?m)^ +.*?\bprintk_cfi_jt\((.*)\);", src)
        assert [args.count(",") for args in calls] == [0, 1, 8, 9], src
        assert all(re.search(r"\b(?:0x30|48)\b", call) for call in calls[-2:]), src
        assert re.search(r"\b(?:0x75|117)\b", calls[-1]) and "__builtin_trap" not in src, src
        # A signed C result must not fill X0[63:32] with ones.
        assert "return 0;" in src or re.search(r"\(uint32_t\)\(*printk_cfi_jt\(", src), src


def check_cfi_format_forwarders(neverd, folder):
    """A tail slot must not rebuild a variadic call with only the format."""
    start, base, table = 0x1800, 0x650000, 0x600
    for elf, width in ((False, 8), (True, 4)):
        dests = {"panic": 0x420, "printk": 0x440, "ordinary": 0x460}
        # The last name alone is not evidence: its branch goes elsewhere.
        slots = (("panic", "panic"), ("printk", "printk"), ("_printk", "ordinary"))
        symbols = [("__cfi_jt_start", 0x10, 1, table, 0),
                   ("__cfi_jt_end", 0x10, 1, table + len(slots) * width, 0)]
        symbols.extend((name, 0x12, 1, addr, 8) for name, addr in dests.items())
        symbols.extend((name + ".cfi_jt", 2, 1, table + i * width, width)
                       for i, (name, _) in enumerate(slots))
        data = make_image(start, version="5.15.0", extra_symbols=[
            (pc, ("t" if info == 2 else "T") + name) for name, info, _, pc, _ in symbols])
        struct.pack_into("<II", data, dests["panic"], BTI, 0x14000000)
        struct.pack_into("<II", data, dests["printk"], 0xAA0103E0, RET)
        struct.pack_into("<II", data, dests["ordinary"], add_w0(1), RET)
        for i, (_, target) in enumerate(slots):
            pc = table + (i + 1) * width - 4
            if width == 8:
                struct.pack_into("<I", data, pc - 4, BTI)
            struct.pack_into("<I", data, pc, branch(pc, dests[target]))
        path = folder / ("format.elf" if elf else "format.Image")
        path.write_bytes(linked_elf(data, start, base, extra_symbols=symbols) if elf else data)
        opts = [str(path)] if elf else [str(path), "--loader=binary", "--processor=aarch64",
                                        f"--load-base={base:#x}"]
        for i, (name, target) in enumerate(slots):
            entry = base + table + i * width
            for text in kernel_sources(neverd, opts, entry, folder / "format.c"):
                if target != name:
                    assert "naked" not in text and "ordinary(" in text, text
                    continue
                result = "void" if name == "panic" else "int32_t"
                assert re.search(rf"\b{result} {name}_cfi_jt\([^,]+, \.\.\.\)", text), text
                assert "naked" in text and "__builtin_trap" not in text, text
                # A naked variadic *definition* can spill the register bank
                # over the caller's stack. Only the declaration uses '...'.
                assert not re.search(r"\.\.\.\)\s*\{", text), text
                assert re.search(r"void \w+\(void\)\s*\{\s*__asm__\(", text), text
                assert ("bti c" in text) == (width == 8), text
                assert f"b __neverd_aarch64_code_{base + dests[name]:x}" in text, text


def check_cfi_void_callbacks(neverd, folder):
    """The physical slot forwards the body ABI, not the last X0 in the body."""
    start, entry, table, base = 0x1800, 0x800, 0xA00, 0x760000
    digest = "1eaf0123456789abcdef0123456789aa"
    for version, width, separator in (("5.10.0", 8, "$"), ("5.15.0", 4, ".")):
        suffix = separator + digest
        callbacks = (("get_boottime_timespec" + suffix, "timespec64* tp"),
                     ("drm_self_refresh_helper_entry_work" + suffix, "work_struct* work"),
                     ("tcp_tasklet_func" + suffix,
                      "uint64_t data" if width == 8 else "tasklet_struct* t"),
                     ("sk_free", "sock* sk"),
                     ("__rcu_read_lock", ""),
                     ("__free_pages", "page* page_2, uint32_t order"))
        other = entry + 0x100
        # A valid spelling without the right body and an incomplete hash
        # must both leave the integer result alone.
        slots = [(name, entry + i * 16, prototype)
                 for i, (name, prototype) in enumerate(callbacks)]
        slots.append(("tcp_tasklet_func" + separator + "a" * 32, other, None))
        slots.append(("get_boottime_timespec" + suffix[:-1], other + 16, None))
        symbols = [("__cfi_jt_start", 0x10, 1, table, 0),
                   ("__cfi_jt_end", 0x10, 1, table + width * len(slots), 0)]
        for i, (name, target, _) in enumerate(slots):
            symbols.extend([("other" if target == other else name, 2, 1, target, 12),
                            (name + ".cfi_jt", 2, 1, table + i * width, width)])
        raw = make_image(start, version=version,
                         symbol_prefixes=("tget_boottime_", "ttcp_tasklet_", "tsk_free",
                                          "tdrm_self_", "t__rcu_read_", "t__free_pages"),
                         extra_symbols=[(pc, ("t" if t == 2 else "T") + n)
                                        for n, t, _, pc, _ in symbols])
        for i, (_, target, prototype) in enumerate(slots):
            result = 0x528000E0 if prototype == "" else add_w0(1)
            struct.pack_into("<3I", raw, target, BTI, result, RET)
            slot = table + width * i
            if width == 8:
                struct.pack_into("<I", raw, slot, BTI)
            pc = slot + width - 4
            struct.pack_into("<I", raw, pc, branch(pc, target))
        for elf in (False, True):
            path = folder / ("tasklet.elf" if elf else "tasklet.Image")
            path.write_bytes(linked_elf(raw, start, base, extra_symbols=symbols) if elf else raw)
            opts = [str(path)] if elf else [str(path), "--loader=binary", "--processor=aarch64",
                                            f"--load-base={base:#x}"]
            for i, (_, target, prototype) in enumerate(slots):
                for pc in (target, table + width * i):
                    for text in kernel_sources(neverd, opts, base + pc, folder / "tasklet.c"):
                        assert "__builtin_trap" not in text, text
                        if prototype is not None:
                            if prototype:
                                assert f"({prototype}) {{" in text, text
                            else:
                                assert re.search(r"^void \w+\((?:void)?\) \{", text, re.M), text
                            assert "return;" in text and "return " not in text, text
                        else:
                            assert "return " in text and "return;" not in text, text


def check_cfi_callback(neverd, folder):
    # The call goes through one linker slot. Preserve both incoming
    # pointers and the third (null) operand, not the slot's B as a new ABI.
    start, caller, handler, other, slot = 0x1800, 0x300, 0x380, 0x3C0, 0x400
    name = "__ubsan_handle_cfi_check_fail"
    for elf, width, target in ((False, 4, handler), (True, 8, handler),
                               (True, 8, other)):
        base = 0x650000
        symbols = [("__cfi_check_fail", 2, 1, caller, 28),
                   ("handle_cfi_failure", 2, 1, handler + 16, 12),
                   (name, 0x12, 1, handler, 12), ("other", 0x12, 1, other, 8),
                   ("__cfi_jt_start", 0x10, 1, slot, 0),
                   (name + ".cfi_jt", 2, 1, slot, width),
                   ("__cfi_jt_end", 0x10, 1, slot + width, 0)]
        data = make_image(start, version="5.15.0", extra_symbols=[
            (pc, ("t" if info == 2 else "T") + symbol) for symbol, info, _, pc, _ in symbols])
        struct.pack_into("<7I", data, caller, BTI, PUSH_LR, 0xB4000060, 0xAA1F03E2,
                         branch(caller + 16, slot) | 1 << 31, POP_LR, RET)
        struct.pack_into("<3I", data, handler, BTI, 0xF9000001, RET)
        struct.pack_into("<3I", data, handler + 16, BTI, 0xF900001F, RET)
        struct.pack_into("<2I", data, other, add_w0(1), RET)
        struct.pack_into("<I", data, slot, BTI)
        pc = slot + width - 4
        struct.pack_into("<I", data, pc, branch(pc, target))
        path = folder / ("callback.elf" if elf else "callback.Image")
        path.write_bytes(linked_elf(data, start, base, extra_symbols=symbols) if elf else data)
        opts = [str(path)] if elf else [str(path), "--loader=binary", "--processor=aarch64",
                                        f"--load-base={base:#x}"]
        for text in kernel_sources(neverd, opts, base + caller, folder / "callback.c"):
            assert "void __cfi_check_fail(void* data, void* ptr)" in text, text
            assert "__builtin_trap" not in text and "return data" not in text, text
            match = re.search(rf"(?m)^ +{name}_cfi_jt\((.*)\);", text)
            if target == handler:
                assert match and match.group(1).count(",") == 2, text
                assert "data" in match[1] and "ptr" in match[1], text
            else:
                assert not match or match[1].count(",") != 2, text
        if target == handler:
            for text in kernel_sources(neverd, opts, base + handler + 16, folder / "report.c"):
                assert "void handle_cfi_failure(void* ptr)" in text, text


def check_cfi_slots(neverd, folder):
    # LLVM's STT_FUNC sizes describe a group, not the individual tail
    # branches. The type-id alias can precede a real entry at the same VA.
    start, base, table = 0x1000, 0x530000, 0x400
    for width, elf in ((8, True), (4, True), (4, False), (8, False)):
        end = table + 3 * width + (32 if width == 8 else 0)
        entries = ("alpha.cfi_jt", "beta.cfi_jt", "gamma")
        targets = ("alpha", "beta", "gamma.cfi")
        cases = ("ok", "no-end", "link", "internal", "storage", "duplicate", "gap")
        for case in cases + (("stripped",) if elf else ()):
            symbols = [("__cfi_jt_start", 0x10, 1, table, 0),
                       ("__typeid__ZTSFivE_global_addr", 2, 1, table + width, 1),
                       ("after_table", 0x12, 1, end, 16)]
            if case != "no-end":
                symbols.append(("__cfi_jt_end", 0x10, 1, end, 0))
            if case == "duplicate":
                symbols.append(("__cfi_jt_end", 0x10, 1, end + 8, 0))
            for i, (name, target) in enumerate(zip(entries, targets)):
                symbols.extend(((name, 2, 1, table + i * width, 3 * width),
                                (target, 0x12, 1, table - 32 + i * 8, 8)))
            symbols.append(("__typeid__ZTSFvvE_global_addr", 2, 1, table + 2 * width, 1))
            if case == "stripped":
                # The middle slot has no symbol; the last retains only its type ID.
                symbols = [s for s in symbols if s[0] not in {
                    "beta.cfi_jt", "gamma", "__typeid__ZTSFivE_global_addr"}]
            labels = [(at, ("t" if info == 2 else "T") + name)
                      for name, info, _, at, _ in symbols]
            data = bytearray(make_image(start, extra_symbols=labels))
            struct.pack_into("<4I", data, end, BTI, add_w0(13), add_w0(21), RET)
            for i in range(3):
                at, target = table + i * width, table - 32 + i * 8
                struct.pack_into("<II", data, target, add_w0(i + 1), RET)
                if width == 8:
                    struct.pack_into("<I", data, at, BTI)
                    at += 4
                if i == 1 and case == "internal":
                    target = table
                if i == 1 and case == "storage":
                    target = start + REPLACEMENT_OFFSET
                word = branch(at, target)
                if i == 1 and case == "link":
                    word |= 0x80000000  # BL is not a slot.
                struct.pack_into("<I", data, at, word)
            if case == "gap":
                data[table + width:table + 2 * width] = bytes(width)
            path = folder / f"cfi-{width}-{elf}-{case}"
            path.write_bytes(linked_elf(data, start, base, extra_symbols=symbols) if elf else data)
            opts = [] if elf else ["--loader=binary", "--processor=aarch64",
                                   f"--load-base={base:#x}"]
            rows = {int(row["addr"], 16) - base: (row["name"], row["size"])
                    for row in json.loads(subprocess.check_output(
                        [neverd, "funcs", str(path), *opts, "--json"]))}
            if case in ("ok", "stripped"):
                for i, name in enumerate(entries):
                    item = rows.get(table + i * width)
                    assert item and item[1] == width, (case, width, elf, i, item)
                    if case == "ok" or not i:
                        assert item[0] == name, (case, width, elf, i, item)
                assert not any(table + 3 * width <= a < end for a in rows), rows
                if elf:
                    assert rows[end] == ("after_table", 16), rows[end]
                else:
                    # Even exact bytes and matching aliases cannot extend a
                    # discovered slot into its neighbour or linker padding.
                    # A full-sized routine at the exclusive bound still matches.
                    pat = folder / "slots.pat"
                    for names in (entries, ("__cfi_jt_start", "__typeid__ZTSFivE_global_addr")):
                        candidates = [(table + i * width, n) for i, n in enumerate(names)]
                        candidates.append((end, "after_table"))
                        lines = [f"{data[a:a + 16].hex().upper()} 00 0000 0010 :0000 {n}"
                                 for a, n in candidates]
                        pat.write_text("\n".join((*lines, "---", "")))
                        hits = json.loads(subprocess.check_output(
                            [neverd, "sigs", str(path), *opts, "--json", "--sig-file", pat]))
                        assert [(int(hit["addr"], 16), hit["name"]) for hit in hits] == [
                            (base + end, "after_table")], (width, hits)
            elif elf:
                assert rows[table][1] == 3 * width, (case, width, rows[table])
            else:
                assert rows.get(table, ("", 0))[1] != width, (case, width, rows[table])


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


def check_btf_word_result(neverd, folder):
    path, output = folder / "kernel", folder / "word.c"
    entry, btf, base = 0x200, 0x800, 0x540000
    opts = [str(path), "--loader=binary", "--processor=aarch64",
            f"--load-base={base:#x}", "--no-debug", f"--func={base + entry:#x}"]
    # The parameter is not read. Only a checked direct return can supply
    # its width and name. Neither the size nor a tag alone is sufficient.
    for case in ("whole", "typedef", "signed", "pointer", "short", "offset",
                 "union", "bitfield", "padding", "multiple", "anonymous",
                 "duplicate", "alias", "weak", "variadic", "conflict"):
        member = {"short": 2, "pointer": 3}.get(case, 1)
        info = (5 if case == "union" else 4) << 24
        if case == "bitfield":
            info |= 1 << 31
        field = ("bits" if case != "anonymous" else 0, member,
                 32 << 24 if case == "bitfield" else 8 if case == "offset" else 0)
        fields = field + ("extra", 2, 64) if case == "multiple" else field
        records = [("unsigned long", 1 << 24, 8, 0x01000040 if case == "signed" else 64),
                   ("unsigned int", 1 << 24, 4, 32), (0, 2 << 24, 0),
                   ("handle", info | (len(fields) // 3),
                    16 if case in ("padding", "multiple") else 8, *fields),
                   ("handle_t", 8 << 24, 4)]
        args = ("sequence", 2, 0, 0) if case == "variadic" else ("sequence", 2)
        records += [(0, 13 << 24 | (len(args) // 2), 5 if case == "typedef" else 4,
                     *args), ("make_handle", 12 << 24, 6)]
        if case == "duplicate":
            records.append(records[-1])
        table = scalar_btf(records)
        symbols = [(entry, ("W" if case == "weak" else "T") + "make_handle"),
                   (btf, "D__start_rodata"), (btf, "R__start_BTF"),
                   (btf + len(table), "R__stop_BTF"),
                   (btf + len(table), "D__end_rodata")]
        if case == "alias":
            symbols.append((entry, "Tother_handle"))
        data = make_image(0x1000, extra_symbols=symbols, modern_kallsyms=True)
        # Only the conflicting case tests an extra incoming register.
        struct.pack_into("<4I", data, entry, BTI, 0xB4000021 if case == "conflict" else NOP,
                         0xD28000E0, RET)
        data[btf:btf + len(table)] = table
        path.write_bytes(data)
        for mode in ("decompile", "fast-decompile"):
            subprocess.run([neverd, mode, *opts, "-o", str(output)], check=True)
            text = output.read_text()
            if case in ("whole", "typedef"):
                assert re.search(r"\buint64_t make_handle\(uint32_t [^)]*sequence", text), text
                assert "return " in text, text
            else:
                assert "sequence" not in text, (mode, case, text)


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
    # The prefixed linker alias may appear on either side of the
    # host spelling. Neither repeated labels nor a second FUNC qualify.
    entries += [(0x310, "Thost_call"), (0x320, "T__kvm_nvhe_host_reverse"),
                (0x330, "Thost_weak"), (0x340, "Thost_extra"),
                (0x350, "Thost_conflict"), (0x360, "Thost_split"),
                (0x370, "Thost_third"), (0x380, "thost_local"),
                (0x390, "Thost_repeated")]
    slots = [(jt + 4, "ttake_flags.cfi_jt"), (jt + 8, "Tsend_flags"),
             (jt + 16, "Tcheck_third"), (jt + 20, "Wweak_slot"),
             (jt + 24, "tlocal_only.cfi_jt")]
    symbols = entries + slots + [(0x230, "Tsome_alias"), (jt, "T__cfi_jt_start"),
                                 (jt + 28, "T__cfi_jt_end"), (btf, "D__start_rodata"),
                                 (btf, "R__start_BTF")]
    symbols += [(0x310, "T__kvm_nvhe_host_call"), (0x320, "Thost_reverse"),
                (0x330, "W__kvm_nvhe_host_weak"), (0x340, "T__kvm_nvhe_host_extra"),
                (0x340, "tother"), (0x350, "T__kvm_nvhe_host_conflict"),
                (0x360, "T__kvm_nvhe_host_split"), (0x3A0, "t__kvm_nvhe_host_split"),
                (0x370, "T__kvm_nvhe_host_third"), (0x380, "T__kvm_nvhe_host_local"),
                (0x390, "T__kvm_nvhe_host_repeated"), (0x3B0, "thost_repeated")]
    for text in ("take_flags", "local_only", "weak_only", "has_alias",
                 "two_addresses", "two_types", "two_types", "test_third",
                 "load_and_test", "branch_on_third", "test_loaded",
                 "send_flags", "check_third", "weak_slot", "host_call", "host_reverse",
                 "host_weak", "host_extra", "host_conflict", "host_split", "host_third",
                 "host_local", "host_repeated", "__kvm_nvhe_host_conflict",
                 "__kvm_nvhe_host_conflict"):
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
    for at, first in ((0x270, BTI), (0x280, 0x39C00008), (0x2A0, 0xB9400002),
                      (0x370, BTI)):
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
            elif at in (0x310, 0x320):
                host = "host_call" if at == 0x310 else "host_reverse"
                assert re.search(r"\bint32_t " + host + r"\([^)]*owner[^)]*,[^)]*flags", text), text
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


def receiver_flags_image(case):
    """Two declared wrappers pass a shared record and one live flag."""
    # 1=unsigned, 2=record, 3=record*, 4=public proto, 5=private proto.
    records = [("u32", 1 << 24, 4, 32),
               ("context", 4 << 24 | 1, 8, "count", 1, 0),
               (0, 2 << 24, 2),
               (0, 13 << 24 | 1, 1, "ctx", 3),
               (0, 13 << 24 | 3, 1, "ctx", 3, "fixed", 1, "toggle", 3 if case == "mixed" else 1),
               ("begin_read", 12 << 24 | 1, 4),
               ("combine", 12 << 24, 5),
               ("finish_read", 12 << 24 | 1, 4),
               ("consume", 12 << 24 | 1, 5)]
    if case == "third":
        records.append(("another_read", 12 << 24 | 1, 4))
    btf = 0x800
    table = scalar_btf(records)
    left, right, helper = 0x200, 0x280, 0x300
    local = left + 7 * 4

    def wrapper(a, flag, edit):
        return [BTI, PUSH_LR, flag, edit, branch(a + 16, local) | 0x80000000,
                POP_LR, RET]

    # mov w1,wzr / mov w1,#1. Neither wrapper needs the last register.
    first = wrapper(left, 0x2A1F03E1, NOP)
    second = wrapper(right, 0x2A1F03E1 if case == "same" else 0x52800021,
                     {"extra": 0x52800022, "extra64": 0xAA0003E2,
                      "changed": 0xAA0303E0, "flag": 0x2A0303E1}.get(case, NOP))
    # Read the record and use w1. Some controls read/forward w2 explicitly or implicitly.
    body = [BTI, 0xB9400008, 0x0B010100, RET]
    if case == "unused":
        body[2] = 0x2A0803E0
    if case == "wide":
        body[2] = 0xD360FC20  # lsr x0, x1, #32: not a W flag
    if case == "read":
        body.insert(3, 0x0B020000)
    if case == "read64":
        body.insert(3, 0x8B020000)
    if case == "branch":
        body = [BTI, 0xB9400008, 0x0B010100, 0x34000040, 0x0B020000, RET]
    if case in ("pass", "indirect"):
        call = 0xD63F0120 if case == "indirect" else branch(local + 16, helper) | 0x80000000
        body = [BTI, PUSH_LR, 0xB9400008, 0x0B010101, call, POP_LR, RET]
    symbols = [(left, "Tbegin_read"), (local, "tcombine"),
               (local + 4 * len(body), "tend_combine"),
               (right, ("W" if case == "weak" else "T") + "finish_read"),
               (right + 4 * len(second), "tend_finish"),
               (helper, "Tconsume"), (helper + 12, "tend_consume"),
               (btf, "D__start_rodata"), (btf, "R__start_BTF"),
               (btf + len(table), "R__stop_BTF"), (btf + len(table), "D__end_rodata")]
    if case == "third":
        symbols += [(0x380, "Tanother_read"), (0x39C, "tend_another")]
    data = make_image(0x1000, version="5.15.0", extra_symbols=symbols, modern_kallsyms=True)
    data[btf:btf + len(table)] = table
    for a, words in [(left, first), (local, body + [BTI, RET]), (right, second + [BTI, RET]),
                     (helper, [BTI, 0x2A0203E0, RET, BTI, RET])]:
        struct.pack_into(f"<{len(words)}I", data, a, *words)
    if case == "third":
        struct.pack_into("<9I", data, 0x380, *wrapper(0x380, 0x52800021, 0x52800022), BTI, RET)
    if case == "patch":
        record = 0x1000 + TABLE_OFFSET
        struct.pack_into("<iiHBB", data, record, right + 12 - record,
                         0x240 - record - 4, 17, 4, 4)
        struct.pack_into("<I", data, 0x240, 0x52800022)
    return data, local, left, right


def check_receiver_flags(neverd, folder):
    path, output = folder / "kernel", folder / "flags.c"

    def emit(route, entry):
        subprocess.run([neverd, *route, str(path), "--loader=binary", "--processor=aarch64",
                        "--load-base=0x540000", "--no-debug", f"--func={0x540000 + entry:#x}",
                        "-o", str(output)], check=True)
        return output.read_text()

    high = ["export", "--format=decompile"]
    data, local, left, right = receiver_flags_image("specialized")
    path.write_bytes(data)
    for route in (high, ["decompile", "--llvm"], ["decompile", "--llvm", "--llvm-opt=O0"]):
        text = emit(route, local)
        # The machine input survives, but neither source flag name is proved.
        assert re.search(r"\bcombine\(void\s*\*\s*ctx, uint32_t arg1\)\s*\{", text), text
        assert "__builtin_trap" not in text and "toggle" not in text and "fixed" not in text, text
        for entry, name, flag in ((left, "begin_read", 0), (right, "finish_read", 1)):
            text = emit(route, entry)
            assert re.search(rf"\b{name}\(void\s*\*\s*ctx\)\s*\{{", text), text
            calls = [line for line in text.splitlines() if "combine(" in line and "ctx" in line]
            assert len(calls) == 1 and calls[0].count(",") == 1, text
            assert re.search(rf"\b{flag}\b", calls[0].split(",")[1]), text
            assert "__builtin_trap" not in text, text

    for case in ("extra", "extra64", "changed", "flag", "unused", "read", "read64",
                 "branch", "weak", "mixed", "pass", "indirect", "same", "third", "patch", "wide"):
        data, local, _, _ = receiver_flags_image(case)
        path.write_bytes(data)
        text = emit(high, local)
        decl = re.search(r"\bcombine\(([^)]*)\)\s*\{", text)
        assert decl and len(decl[1].split(",")) == 3 and "toggle" in decl[1], (case, text)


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


def check_shared_kernel_names(neverd, folder):
    # A private callback can precede an unrelated strong global of the
    # same name. Keep literal suffixes and the stable order among locals.
    labels = [(0x400, "tread_mode"), (0x440, "tread_mode"), (0x480, "Tread_mode"),
              (0x4C0, "Tread_mode_0"), (0x500, "tset_mode"),
              (0x500, "tset_mode.0123456789abcdef0123456789abcdef"), (0x540, "Tset_mode"),
              (0x580, "tget_limit"), (0x5C0, "Tget_limit"), (0x600, "Tget_limit"),
              (0x640, "tdo_work"), (0x680, "Wdo_work"), (0x6C0, "tget_state"),
              (0x700, "Tget_state"), (0x700, "Tother_state")]
    data = make_image(0x1000, version="5.15.1-android13-1-fixture",
                      modern_kallsyms=True, extra_symbols=labels,
                      symbol_prefixes=("tset_mode.", "0123456789abcdef", "tread_", "Tget_"),
                      banner_offset=0xB00)
    for pc, _ in labels:
        struct.pack_into("<5I", data, pc, BTI, PUSH_LR, 0x528000E0, POP_LR, RET)
    for efi, base in ((False, 0x540000), (True, 0)):
        path = folder / ("shared.efi" if efi else "shared.Image")
        path.write_bytes(with_efi_stub(data) if efi else data)
        opts = [str(path), "--no-debug"]
        if not efi:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        listed = {int(row["addr"], 16) - base: row["name"] for row in rows}
        assert listed[0x480] == "read_mode" and listed[0x4C0] == "read_mode_0", listed
        assert (listed[0x400], listed[0x440]) == ("read_mode_1", "read_mode_2"), listed
        assert (listed[0x500], listed[0x540]) == ("set_mode_0", "set_mode"), listed
        for pc, name in ((0x580, "get_limit"), (0x640, "do_work"), (0x6C0, "get_state")):
            assert listed[pc] == name, listed
        output = folder / "shared.c"
        for mode in ("decompile", "fast-decompile"):
            for pc in (0x400, 0x480, 0x500, 0x540):
                subprocess.run([neverd, mode, *opts, f"--func={base + pc:#x}",
                                "-o", str(output)], check=True)
                text = output.read_text()
                assert re.search(rf"\b{listed[pc]}\(", text), text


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
            for variant in ({}, dict(offset=4), dict(binding="t"), dict(binding="W"),
                            dict(alias=True), dict(changed=True)):
                patched = cfi_alternative_owner(step, **variant)
                item = listing(patched, mode, 0x240)
                typed = re.search(r"\bint32_t handle_event\(void\s*\*", item)
                assert bool(typed) == (not variant), (step, variant, item)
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
                # The full-width argument may have an explicit ABI cast.
                # A byte or halfword cast is not the same call.
                assert re.search(r"\bfinish_local\((?:0x2001|\(uint32_t\)\(0x2001\)),", text), text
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
    def dispatch(width=1, *, change=None, end=0x820, offsets=None, patch=0, framed=False,
                 second=False, third=None, back=False, alt=None, suffix=None, hole=0):
        after = 0x288 if second else 0x244
        if suffix is not None:
            after += 4 + hole
        labels = [(0x200, "tdispatch"), (after, "tafter_dispatch"),
                  (0x800, "D__start_rodata"), (end, "D__end_rodata")]
        if patch:
            labels += [(0x700, "D__start___jump_table"), (0x710, "D__stop___jump_table")]
        if framed:
            unwind = kernel_frame_table(0xA00, [(0x200, after - 0x200), (after, 8)])
            labels += [(0xA00, "R__eh_frame_start"), (0xA00 + len(unwind), "R__eh_frame_end")]
        image = make_image(0x1000, extra_symbols=labels, modern_kallsyms=True)
        if framed:
            image[0xA00:0xA00 + len(unwind)] = unwind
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
        # The selector still defeats the dispatch proof, not the independent extent.
        assert dispatch(width, patch=0x21C, framed=True) == 0x44, width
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
    # An indexed W load and MOVN X are also independent only
    # where their destination does not overwrite a live register.
    for word in (0xB8696902, 0x92804042,
                 0x92401C02, 0x12000802, 0xD348A802, 0x53034402, 0xAA000022,
                 0xB2640FE2, 0x32040FE2, 0xD378DC22, 0x53087C22, 0xF28000E2,
                 0x72800102, 0xB3781C02, 0x9348FC02, 0xB9800822):
        assert copied(before=word) == 0x50, hex(word)
        assert copied(between=word) == 0x50, hex(word)
        assert copied(before=word & ~31) == 0, hex(word)
        assert copied(between=word & ~31 | 9) == 0, hex(word)
        assert scheduled(change=[(0x22C, word & ~31 | 10)])[0x200] == 0, hex(word)
    # Reject flag changes and reserved encodings for shifts and masks.
    for word in (0xF2401C22, 0x72003C22, 0x53434402, 0x53234402, 0x53038402,
                 0xD308A802, 0x72C00102, 0x12400802, 0x9240FC02,
                 0xB8690902, 0x12C04042):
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


def check_cfi_frame_group(neverd, folder):
    path, output = folder / "kernel", folder / "frame.c"
    link, base = 0xFFFF800012000000, 0x540000
    table, jt = 0x800, 0x600
    name = "__arm64_compat_sys_unlisted"
    opts = [str(path), "--loader=binary", "--processor=aarch64",
            f"--load-base={base:#x}", "--no-debug", f"--func={base + 0x240:#x}"]

    def build(step, *, repeat=False, weak=False, binding="T", alias=False,
              conflict=False, broken=False, prefix=True,
              boundary=None, third_copy=False, unlisted_copy=False):
        extra = [(table, "D__start_rodata"), (table, "Dsys_call_table"),
                 (table + 16, "D__end_rodata")]
        if boundary:
            extra.append((jt + step, boundary))
            if third_copy:
                extra.append((jt + step, boundary))
        if unlisted_copy:
            extra.append((jt + 3 * step, "t" + name + ".cfi_jt"))
        if alias:
            extra.append((0x240, "Tother_handler"))
        data = unlabelled_cfi_group(
            step, first="T__arm64_sys_one",
            second=("W" if weak else "T") + "__arm64_sys_two",
            third=binding + (name if prefix else "unrelated"), extra=extra)
        first = link + jt + step
        struct.pack_into("<QQ", data, table, first, first if repeat else first + step)
        if broken:
            struct.pack_into("<I", data, jt + 4 * step - 4, RET)
        if conflict:
            # cmp x1, #0; mov w0, #7; ret
            struct.pack_into("<III", data, 0x244, 0xF100003F, 0x528000E0, RET)
        return data

    def typed(action, data):
        path.write_bytes(data)
        subprocess.run([neverd, action, *opts, "-o", str(output)], check=True)
        text = output.read_text()
        assert "return " in text, text
        return "regs" in text.split("{", 1)[0]

    for action in ("decompile", "fast-decompile"):
        for step in (4, 8):
            assert typed(action, build(step)), (action, step, output.read_text())
        repeated = "t__arm64_sys_one.cfi_jt"
        assert typed(action, build(8, boundary=repeated)), output.read_text()
        for options in (dict(boundary="tunrelated.cfi_jt"), dict(unlisted_copy=True),
                        dict(boundary="T" + repeated[1:]),
                        dict(boundary="Dunrelated"),
                        dict(boundary=repeated, third_copy=True),
                        dict(repeat=True), dict(weak=True), dict(binding="W"),
                        dict(binding="t"), dict(alias=True), dict(broken=True),
                        dict(prefix=False), dict(conflict=True)):
            assert not typed(action, build(8, **options)), (action, options, output.read_text())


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
        assert match and re.search(r"\breturn\b", text), text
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
            # Preserve the explicit result under test after cbz x1, next.
            struct.pack_into("<III", data, 0x224, 0xB4000021, 0xD28000E0, RET)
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


def check_kernel_frame_extents(neverd, folder):
    # A flat kernel has no section directory. The two kallsyms bounds
    # enclose a CIE and signed field-relative FDEs, not executable bytes.
    # The next routine's type word happens to encode a call into a leaf.
    start, at, table, base = 0x1000, 0x300, 0xA00, 0x840000
    following, leaf = at + 20, at + 68
    path = folder / "frames.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]

    def entries(prefix="", *, missing=False, malformed=False, duplicate=False,
                span=16, type_word=True):
        cie = bytes.fromhex("10000000 00000000 017a5200 017c1e01 1b0c1f00")
        frames = bytearray(cie)
        for addr, size in [(following, 8), (at, span), (leaf, 12),
                           (leaf + 16, 8), (leaf + 32, 8)]:
            offset = len(frames)
            frames.extend(struct.pack("<IIiII", 16, offset + 4,
                                      addr - (table + offset + 8), size, 0))
        if malformed:
            struct.pack_into("<I", frames, len(cie), len(frames) + 4)
        labels = [(at, "tdelay_prologue"), (following, "Tafter_type"),
                  (leaf, "tleaf"), (leaf + 16, "tleaf.cold"),
                  (leaf + 32, "Ddata_object"), (leaf + 44, "Tafter_data"),
                  (table, "R" + prefix + "__eh_frame_start")]
        if not missing:
            labels.append((table + len(frames), "R" + prefix + "__eh_frame_end"))
        if duplicate:
            labels.append((table + 4, "R" + prefix + "__eh_frame_start"))
        if type_word:
            labels.append((leaf + 64, "Treport_cfi_failure"))
        data = make_image(start, extra_symbols=labels)
        data[table:table + len(frames)] = frames
        struct.pack_into("<7I", data, at, cbz_w1(at, at + 8), RET, add_w0(4), RET,
                         branch(at + 16, leaf + 4) | (1 << 31), add_w0(9), RET)
        struct.pack_into("<3I", data, leaf, add_w0(1), add_w0(3), RET)
        for other in (16, 32, 64):
            struct.pack_into("<2I", data, leaf + other, add_w0(7), RET)
        path.write_bytes(data)
        return {int(row["addr"], 16) - base: (row["name"], row["size"])
                for row in json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))}

    for prefix in ("", "__pi_"):
        rows = entries(prefix)
        assert rows.get(at) == ("delay_prologue", 16), rows.get(at)
        assert rows.get(following) == ("after_type", 8), rows.get(following)
        assert rows.get(leaf) == ("leaf", 12), rows.get(leaf)
        assert not {leaf + 4, leaf + 16, leaf + 32}.intersection(rows)
        dis = subprocess.check_output([neverd, "disasm", *opts, f"--func={base + at:#x}"],
                                      text=True)
        assert "16 bytes" in dis and "bl\t" not in dis, dis
        for source in kernel_sources(neverd, opts, base + at, folder / "frames.c"):
            assert "delay_prologue(" in source and "after_type(" not in source, source
    for bad in ({"missing": True}, {"malformed": True}, {"duplicate": True}, {"span": 24}):
        assert entries(**bad).get(at) != ("delay_prologue", 16)


def check_linker_frames(neverd, folder):
    """Linker section limits and independent entry symbols can coincide."""
    start, first, second, table = 0x3000, 0x1000, 0x1040, 0x1800
    path, pat = folder / "linker.Image", folder / "linker.pat"
    opts = [str(path), "--loader=binary", "--processor=aarch64", "--json"]
    body = struct.pack("<4I", add_w0(3), add_w0(7), add_w0(11), RET)
    frames = kernel_frame_table(table, [(first, len(body)), (second, len(body))])

    def entries(named=True, framed=True):
        labels = [(first, "T_stext"), (first, "T__irqentry_text_start"),
                  (second, "T_einittext"), (second, "T__exittext_begin"),
                  (second + 32, "Tafter_exit")]
        if named:
            labels.extend([(first, "tfirst_irq"), (second, "texit_leaf")])
        if framed:
            labels.extend([(table, "R__eh_frame_start"),
                           (table + len(frames), "R__eh_frame_end")])
        data = make_image(start, extra_symbols=labels)
        struct.pack_into("<Q", data, 16, 0x8000)
        data[table:table + len(frames)] = frames
        for addr in (first, second):
            data[addr:addr + len(body)] = body
        path.write_bytes(data)
        return {int(f["addr"], 16): (f["name"], f["size"]) for f in json.loads(
            subprocess.check_output([neverd, "funcs", *opts]))}

    for rows in (entries(named=False), entries(framed=False)):
        assert first not in rows and second not in rows, (rows.get(first), rows.get(second))
    rows = entries()
    assert rows.get(first) == ("first_irq", len(body)), rows.get(first)
    assert rows.get(second) == ("exit_leaf", len(body)), rows.get(second)
    for name in ("_stext", "__exittext_begin", "exit_leaf"):
        pat.write_text(f"{body.hex().upper()} 00 0000 0010 :0000 {name}\n---\n")
        matches = json.loads(subprocess.check_output(
            [neverd, "sigs", *opts, "--sig-file", pat]))
        assert [m["name"] for m in matches] == ([name] if name == "exit_leaf" else []), matches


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


def word_argument_joins():
    # Only the cold predecessor saves W2/W3 around a BL. The hot one still
    # has the incoming low word, not proof of the rest of X2. The two
    # calls after the join must each use their own entry-read evidence.
    def routine(pc, target):
        return [
            0xA9BE7BFD, 0xA9015BF5, 0x34000202,  # save frame/x21/x22; cbz w2,slow
            0x5AC00048, 0x5AC01108,              # rbit; clz (count trailing zeros)
            0x1AC82068, 0x0A020103, 0x340000A3,  # join: w3 = (w3 << w8) & w2; cbz
            0x52800060, 0x528000A1, branch(pc + 40, target) | 0x80000000, 0x14000004,
            0x52800080, 0x528000C1, branch(pc + 56, 0x600) | 0x80000000,
            0xA9415BF5, 0xA8C27BFD, RET,
            0x2A0203F5, 0x2A0303F6, 0xAA0003E2,  # slow: save w2/w3; mov x2,x0
            branch(pc + 84, 0x500) | 0x80000000,
            0x2A1603E3, 0x2A1503E2, 0x2A1F03E8, branch(pc + 100, pc + 20),
        ]

    return [
        (0x500, "replace_word", [0x52802AC2, RET]),
        (0x600, "sum_words", [0x0B010000, 0x0B020000, 0x0B030000, RET]),
        (0x640, "take_double", [0x0B010000, 0x8B020000, 0x8B030000, RET]),
        (0x680, "combine_words", [0x0B010000, 0x4A020000, 0x0B030000, RET]),
        (0x700, "join_low", routine(0x700, 0x680)),
        (0x800, "join_high", routine(0x800, 0x640)),
        (0x900, "join_nested", routine(0x900, 0xA00)),
        # May-write is not must-write: when W0 is zero the last add
        # consumes the original X2, not just the W2 read before the BL.
        (0xA00, "take_after_call", [
            PUSH_LR, 0x0B010000, 0x0B020000, 0x0B030000,
            branch(0xA10, 0xA60) | 0x80000000, 0x8B020000, POP_LR, RET]),
        (0xA60, "maybe_replace", [0x34000040, 0xD28000E2, RET]),
    ]


def check_word_argument_joins(neverd, folder):
    def call(text, name, target):
        line, = re.findall(rf"(?mi)^ +[^\n;]*\b(?:{name}|sub_{target:X})\([^\n]+", text)
        return line

    for opts, base in kernel_body_pairs(folder, "word-join", word_argument_joins()):
        for caller in (0x700, 0x800, 0x900):
            for text in kernel_sources(neverd, opts, base + caller, folder / "word-join.c"):
                narrow = [call(text, "sum_words", base + 0x600)]
                if caller == 0x700:
                    narrow.append(call(text, "combine_words", base + 0x680))
                else:
                    wide = (call(text, "take_double", base + 0x640) if caller == 0x800
                            else call(text, "take_after_call", base + 0xA00))
                    assert "__builtin_trap" in wide, text
                    # HighC also checks partial values. A four-byte guard
                    # would let a truncated X2 through despite the trap.
                    if "_known_bytes" in wide:
                        assert "_known_bytes >= 8" in wide, text
                        assert "_known_bytes >= 4" not in wide, text
                for line in narrow:
                    assert "__builtin_trap" not in line or "_known_bytes >= 4" in line, text
                    assert "_known_bytes >= 8" not in line, text


def check_bit_reverse_setup(neverd, folder):
    # Schedule RBIT between two ready arguments and the last one, just
    # as a compiler can do while computing a bitfield or a count.
    caller, target = 0x800, 0xC00
    bodies = [
        (caller, "prepare_bits", [
            PUSH_LR, 0xAA0003E9, 0xD28000A0, 0xD28000E1,  # save x0; x0=5; x1=7
            0x5AC00128, 0x53177D02,  # rbit w8,w9; lsr w2,w8,#23
            branch(caller + 24, target) | 0x80000000, POP_LR, RET]),
        (target, "combine_bits", [0x8B010000, 0x8B020000, RET]),
    ]
    for opts, base in kernel_body_pairs(folder, "bit-reverse", bodies):
        for text in kernel_sources(neverd, opts, base + caller, folder / "bit-reverse.c"):
            assert "__builtin_trap" not in text and "no recovered" not in text, text
            assert re.search(r"(?m)^ +.*\b(?:__builtin_bitreverse32|neverd_llvm_bitreverse_i32|__rbit)\(",
                             text), text
            callee = rf"(?:combine_bits|sub_{base + target:X})"
            assert re.search(rf"(?mi)^ +[^;\n]*\b{callee}\([^,;\n]*\b5[ul]*\)*, "
                             r"[^,;\n]*\b7[ul]*\)*, [^,;\n]+\);", text), text


def check_register_bank_leaf(neverd, folder):
    # A private BL can pass scratch registers. No aggregate pointer is
    # dereferenced by a register-only body; AAPCS64 would not pass X9.
    start, entry, caller = 0x2000, 0xC00, 0x800
    for case, words in (
            ("private", [0x8B080084, 0x8B0900A5, 0xAB05008A, RET]),
            ("private-bti", [BTI, 0x8B080084, 0x8B0900A5, 0xAB05008A, RET]),
            ("scratch", [0xD2800028, 0xD2800049, 0x8B080000, 0x8B090000, RET]),
            ("result", [0xF9000100, 0xF9000501, 0xF9000902, RET])):
        data = make_image(start, extra_symbols=[(caller, "Tdriver"), (caller + 16, "tend")])
        struct.pack_into("<4I", data, caller, PUSH_LR, branch(caller + 4, entry) | 0x80000000,
                         POP_LR, RET)
        struct.pack_into(f"<{len(words)}I", data, entry, *words)
        path = folder / "registers.Image"
        path.write_bytes(data)
        opts = [str(path), "--loader=binary", "--processor=aarch64"]
        for text in kernel_sources(neverd, opts, entry, folder / "registers.c"):
            assert "__builtin_trap" not in text and "no C form" not in text, (case, text)
            if case.startswith("private"):
                assert "naked" in text and "x4, x4, x8" in text and "x5, x5, x9" in text, text
                assert "adds x10, x4, x5" in text, text
            elif case == "scratch":
                assert "naked" not in text and "neverd_x8_body_" not in text, text
            else:
                assert "neverd_x8_body_" in text and "mov x3, x8" in text, text


def check_private_simd_call(neverd, folder):
    """A private BL needs both its register setup and its complete callee."""
    start, caller, entry, cold = 0x2000, 0x800, 0xC00, 0xD00
    data = make_image(start, extra_symbols=[(caller, "Tdriver"), (caller + 36, "tend")])
    # mov w8,w0 ; dup v17.4s,w1 ; mov w7,w2 ; bl (private)
    struct.pack_into("<7I", data, caller, PUSH_LR, 0x2A0003E8, 0x4E040C31, 0x2A0203E7,
                     branch(caller + 16, entry) | 0x80000000, POP_LR, RET)
    # Read v17 and w8; CBZ skips a gap. The cold path rejoins the RET.
    cbz = 0x34000001 | ((cold - entry - 12) // 4) << 5
    struct.pack_into("<6I", data, entry, BTI, 0x4EB11E20, 0x0B0800E1, cbz, 0x11000420, RET)
    struct.pack_into("<2I", data, cold, 0x2A0103E0, branch(cold + 4, entry + 20))
    path, output = folder / "simd-call.Image", folder / "simd-call.c"
    opts = [str(path), "--loader=binary", "--processor=aarch64"]
    linked = 0xFFFFFFC008000000
    for base, word in ((0, 8), (linked, 8), (0, 9), (linked, 9)):
        image = bytearray(data)
        if word == 9:
            # An independent sibling convention, without any X8 use.
            struct.pack_into("<I", image, caller + 4, 0x2A0003E9)  # mov w9,w0
            struct.pack_into("<I", image, entry + 8, 0x0B0900E1)  # add w1,w7,w9
        # No callee name in the Image; local ELF symbol ends before the gap.
        if base:
            binary = folder / "simd-call.elf"
            binary.write_bytes(linked_elf(image, start, base, extra_symbols=[
                ("driver", 0x12, 1, caller, 28), ("unit", 0x02, 1, entry, 24)]))
            args = [str(binary)]
        else:
            path.write_bytes(image)
            args = opts
        for text in kernel_sources(neverd, args, base + entry, output):
            assert "naked" in text and "neverd_x8_body_" not in text, text
            assert "v17.16b" in text and f"add w1, w7, w{word}" in text, text
            assert "cbz w1, .+12" in text and "mov w0, w1" in text and "b .-8" in text, text
            assert "__builtin_trap" not in text, text
        for text in kernel_sources(neverd, args, base + caller, output):
            assert "naked" in text and f"mov w{word}, w0" in text and "v17.4s" in text, text
            # W7 is prepared locally; it does not imply X3..X6 are arguments.
            assert "arg2" in text and "arg3" not in text, text
            assert f"bl __neverd_aarch64_code_{base + entry:x}" in text, text
            assert "__builtin_trap" not in text, text

    # Different branch arms do not jointly prepare a call. A wide write
    # or an unknown intervening BL kills the earlier W8 definition.
    for case in ("split", "wide", "clobber", "carry", "clobber-q", "other-vector", "lane",
                 "caller-storage", "defined", "storage"):
        image = bytearray(data)
        selected = caller
        if case == "split":
            # dup v16 ; cbz w2, .+12 ; mov w8,w0 ; b BL ; dup v17 ; BL
            struct.pack_into("<9I", image, caller, PUSH_LR, 0x4E040C30, 0x34000062, 0x2A0003E8,
                             branch(caller + 16, caller + 24), 0x4E040C31,
                             branch(caller + 24, entry) | 0x80000000, POP_LR, RET)
        elif case == "wide":
            struct.pack_into("<I", image, caller + 12, 0xAA0003E8)  # mov x8,x0
        elif case in ("clobber", "carry", "clobber-q"):
            other = caller + 0x100
            struct.pack_into("<I", image, caller + 12, branch(caller + 12, other) | 0x80000000)
            # mov x8,x0 ; mov v0,v16 ; mov v17,v16. Only v0 preserves both inputs.
            op = {"clobber": 0xAA0003E8, "carry": 0x4EB01E00, "clobber-q": 0x4EB01E11}
            struct.pack_into("<2I", image, other, op[case], RET)
        elif case == "other-vector":
            struct.pack_into("<I", image, caller + 8, 0x4E040C32)  # dup v18.4s,w1
        elif case == "lane":
            struct.pack_into("<I", image, caller + 8, 0x4E0C1C31)  # mov v17.s[1],w1
        elif case == "caller-storage":
            # The caller itself uses the hidden result pointer before reusing W8.
            struct.pack_into("<8I", image, caller, PUSH_LR, 0xF9000102, 0x2A0003E8,
                             0x4E040C31, 0x2A0203E7, branch(caller + 20, entry) | 0x80000000,
                             POP_LR, RET)
        elif case == "defined":
            selected = entry
            struct.pack_into("<I", image, entry, 0x2A0003E8)  # mov w8,w0
        else:
            selected = entry
            struct.pack_into("<I", image, entry + 8, 0x0B080041)  # add w1,w2,w8
            struct.pack_into("<I", image, entry + 16, 0xF9000101)  # str x1,[x8]
        path.write_bytes(image)
        for text in kernel_sources(neverd, opts, selected, output):
            if case in ("storage", "caller-storage"):
                assert "neverd_x8_body_" in text, text
            elif case == "carry":
                assert "naked" in text and "__builtin_trap" not in text, text
                assert text.count("bl __neverd_aarch64_code_") == 2, text
            else:
                assert "naked" not in text, (case, text)


def check_private_simd_pair(neverd, folder):
    """A register-only leaf transforms both Q arguments using high live-ins."""
    start, caller, entry = 0x2000, 0x800, 0xC00
    data = make_image(start, extra_symbols=[(caller, "Tdriver"), (caller + 28, "tend")])
    # Supply two high registers, then consume both results after the call.
    struct.pack_into("<7I", data, caller, PUSH_LR, 0x4EA21C51, 0x4EA31C76,
                     branch(caller + 12, entry) | 0x80000000, 0xAD000460, POP_LR, RET)
    # cmp w2,#4; b.lo common. Neither live-in is touched in the entry block.
    # Both sides update Q0 and Q1 in place; Q17 is read on only one path.
    words = [BTI, 0x7100105F, 0x54000063, 0x6E311C00, 0x6E311C21,
             0x6E361C00, 0x6E361C21, RET]
    struct.pack_into("<8I", data, entry, *words)
    path, output = folder / "pair.Image", folder / "pair.c"
    raw = [str(path), "--loader=binary", "--processor=aarch64"]
    for base in (0, 0xFFFFFFC008000000):
        if base:
            binary = folder / "pair.elf"
            binary.write_bytes(linked_elf(data, start, base, extra_symbols=[
                ("driver", 0x12, 1, caller, 28), ("local", 0x02, 1, entry, 32)]))
            args = [str(binary)]
        else:
            path.write_bytes(data)
            args = raw
        for text in kernel_sources(neverd, args, base + entry, output):
            assert "__attribute__((naked)) void " in text and "b.lo .+12" in text, text
            for reg in (0, 1):
                for high in (17, 22):
                    assert f"eor v{reg}.16b, v{reg}.16b, v{high}.16b" in text, text
            assert "__builtin_trap" not in text and "unrecovered" not in text, text
        for text in kernel_sources(neverd, args, base + caller, output):
            assert "naked" in text and "stp q0, q1, [x3]" in text, text
            assert f"bl __neverd_aarch64_code_{base + entry:x}" in text, text
            assert "__builtin_trap" not in text, text

    # Q17 alone is insufficient: both paths also need Q22 at the call.
    image = bytearray(data)
    struct.pack_into("<I", image, caller + 8, NOP)
    path.write_bytes(image)
    for text in kernel_sources(neverd, raw, caller, output):
        assert "naked" not in text, text

    # An ordinary scratch vector defined here is not an incoming register.
    # Nor is one input reaching two different destinations a pair of in-outs.
    for other in ([0x4F00E416, 0x6E361C00, 0x6E361C21, RET],
                  [0x6E361C00, 0x6E361C01, RET]):
        image = bytearray(data)
        struct.pack_into(f"<{len(other)}I", image, entry, *other)
        path.write_bytes(image)
        for text in kernel_sources(neverd, raw, entry, output):
            assert "naked" not in text, text


def check_private_simd_dispatch(neverd, folder):
    """Moving a detached suffix must not change BR slot displacements."""
    start, caller, leaf = 0x2000, 0x800, 0xC00
    words = [
        PUSH_LR, 0x4EA31C76, 0xAA0003E9,   # v22 = v3; x9 = x0
        0x53017C25, 0x52800086, 0x6B0600BF, 0x1A86B0A5,  # min(w1 >> 1, 4)
        0xAB050129, 0x4EA11C20, 0x540000E2,  # adds x9,x9,x5; mov; b.hs 16
        branch(caller + 40, leaf) | 0x80000000, 0xAD000460, POP_LR, RET,
        NOP, RET,  # separate function in the gap
        0x91000447, 0xB4FFFF29, 0x10000171, 0xCB090E31, 0xD61F0220,
        BTI, 0x6E0804A0,  # carry and CBZ exclude the first slot
        BTI, 0x6E0804A1, BTI, 0x6E0804A2, BTI, 0x6E0804A3,
        branch(caller + 116, caller + 40),
    ]
    path, output = folder / "dispatch.Image", folder / "dispatch.c"
    args = [str(path), "--loader=binary", "--processor=aarch64"]
    def image_with_patch(site):
        storage = 0xE80
        data = make_image(start, extra_symbols=[(caller, "Tdriver"), (caller + 56, "tend")],
                          extra_records=[(site, storage, 9, 4)])
        struct.pack_into("<30I", data, caller, *words)
        struct.pack_into("<I", data, storage, 0xD5033FDF)  # isb
        struct.pack_into("<4I", data, leaf, BTI, 0x6E361C00, 0x6E361C21, RET)
        return data

    # An alternative inside the unrelated function in the gap is not ours.
    data = image_with_patch(caller + 56)
    path.write_bytes(data)
    for text in kernel_sources(neverd, args, caller, output):
        assert "naked" in text and "__builtin_trap" not in text, text
        assert "br x17" in text and "adr x17, .+36" in text, text
        assert text.count("bti c") == 3 and "b .-60" in text, text
        assert "cbz x9, .-20" in text and "b.hs .+20" in text, text
        assert f"bl __neverd_aarch64_code_{leaf:x}" in text, text
        assert ".altinstructions" not in text, text

    # A patch to the actual preparation of Q22 invalidates the proof.
    path.write_bytes(image_with_patch(caller + 4))
    for text in kernel_sources(neverd, args, caller, output):
        assert "naked" not in text, text

    # Lose the X9 bound on entry to the cold fragment. The BR is no
    # longer certified and the physical writer must not take over.
    struct.pack_into("<I", data, caller + 64, 0x91000449)  # add x9,x2,#1
    path.write_bytes(data)
    for text in kernel_sources(neverd, args, caller, output):
        assert "naked" not in text and "indirect targets not proved" in text, text


def check_integer_log_widths(neverd, folder):
    """Only a single immutable conversion can consume the low W argument."""
    path = folder / "words.elf"
    start, base, fn, ro = 0x1000, 0xFFFFFFC004000000, 0xE00, 0x2000
    log = fn + 64
    for name, prefix in (("binder_debug", 2), ("printk", 1)):
        for fmt, mutable in ((b"%d %016llx", False), (b"%llu %016llx", False),
                             (b"%d %016llx", True)):
            data = make_image(start, version="6.18.0")
            # Forward two unmodified X registers across the fixed prefix.
            code = [PUSH_LR, 0xAA0103E0 | (prefix + 1), 0xAA0003E0 | prefix]
            if prefix == 2:
                code.append(0x52801000)  # mask = 0x80
            delta = ro + 32 - (fn + len(code) * 4)
            code.append(0x10000000 | ((delta >> 2) << 5) | (prefix - 1))
            code.extend((branch(fn + len(code) * 4, log) | 0x80000000,
                         0x528000E0, POP_LR, RET))
            struct.pack_into(f"<{len(code)}I", data, fn, *code)
            struct.pack_into("<I", data, log, RET)
            labels = [("wrapper", 0x12, 1, fn, len(code) * 4), (name, 0x12, 1, log, 4),
                      ("__start_rodata", 0x10, 5, ro, 0),
                      ("__start_ro_after_init", 0x10, 5, ro + (24 if mutable else 96), 0),
                      ("__end_ro_after_init", 0x10, 5, ro + 112, 0),
                      ("__end_rodata", 0x10, 5, ro + 128, 0)]
            blob = bytearray(128)
            blob[32:32 + len(fmt)] = fmt
            path.write_bytes(linked_elf(data, start, base, rodata=blob, extra_symbols=labels))
            for text in kernel_sources(neverd, [str(path)], base + fn, folder / "words.c"):
                calls = re.findall(r"^ +(?:.*?\b)?" + name + r"\((.*)\);", text, re.MULTILINE)
                assert len(calls) == 1 and "__builtin_trap" not in text, text
                call = calls[0]
                if prefix == 2:
                    assert call.startswith("0x80, "), text
                if not mutable and fmt.startswith(b"%d"):
                    assert re.search(r", \(u?int32_t\)\(?arg0\)?, arg1$", call), text
                else:
                    assert call.endswith(", arg0, arg1"), text


def check_void_log_results(neverd, folder):
    """A format prefix is not an integer result. A later W0 write still is."""
    start, fn, log = 0x1000, 0xD00, 0xE80
    for name, mode in (("binder_debug", "flat"), ("binder_debug", "call"),
                       ("binder_debug", "tail"),
                       ("binder_debug", "rewrite"), ("_dev_warn", "call"),
                       ("printk", "call")):
        flat = mode == "flat"
        base, ro = (0, 0xF00) if flat else (0xFFFFFFC004000000, 0x2000)
        prefix = 1 if name == "printk" else 2
        code = [BTI] if mode == "tail" else [BTI, PUSH_LR]
        if name == "binder_debug":
            code.append(0x52801000)  # mov w0,#0x80
        elif name == "_dev_warn":
            code.append(0x91002000)  # add x0,x0,#8 (embedded device)
        delta = ro + 32 - (fn + len(code) * 4)
        code.append(0x10000000 | ((delta >> 2) << 5) | (prefix - 1))
        code.append(branch(fn + 4 * len(code), log) | (0 if mode == "tail" else 1 << 31))
        if mode == "rewrite":
            code.append(0x528000E0)  # mov w0,#7
        if mode != "tail":
            code.extend((POP_LR, RET))
        # The first token includes several characters of the local name.
        symbols = [(fn, "Tlog_wrapper"), (log, "t" + name),
                   (ro, "R__start_rodata"), (ro + 128, "R__end_rodata")]
        data = make_image(start, version="6.18.0", extra_symbols=symbols if flat else (),
                          symbol_prefixes=("tbinder_",) if flat else ())
        struct.pack_into(f"<{len(code)}I", data, fn, *code)
        # X0 is not physically preserved by the logging routine.
        struct.pack_into("<2I", data, log, 0x52800120, RET)
        labels = [("log_wrapper", 0x12, 1, fn, len(code) * 4), (name, 0x12, 1, log, 8),
                  ("__start_rodata", 0x10, 5, ro, 0), ("__end_rodata", 0x10, 5, ro + 128, 0)]
        blob = bytearray(128)
        blob[32:36] = b"msg\0"
        if flat:
            path = folder / f"{name}.Image"
            data[ro:ro + len(blob)] = blob
            path.write_bytes(data)
            opts = [str(path), "--loader=binary", "--processor=aarch64"]
        else:
            path = folder / f"{name}-{mode}.elf"
            path.write_bytes(linked_elf(data, start, base, rodata=blob, extra_symbols=labels))
            opts = [str(path)]
        for text in kernel_sources(neverd, opts, base + fn, folder / "log-result.c"):
            body = text.split(") {", 1)[1]
            assert name + "(" in body and "__builtin_trap" not in body, text
            if mode == "rewrite":
                assert re.search(r"return (?:\(u?int\d+_t\))?\(?7\)?;", body), text
            elif name == "printk":
                assert re.search(r"return [^;]+;", body), text
            else:
                assert not re.search(r"\breturn [^;]+;|= " + name + r"\(", body), text


def check_elf_read_only_formats(neverd, folder):
    """The merged writable ELF .rodata also contains the boot-written tail."""
    path = folder / "format.elf"
    start, base, entry, ro = 0x1000, 0xFFFFFFC004000000, 0xE00, 0x2000
    text = b"\x014kernel message\n\0"
    data = make_image(start)
    for variant, cutoff, expected in (("constant", len(text), False),
                                      ("straddle", len(text) - 1, True),
                                      ("mutable", 0, True),
                                      ("no-bound", len(text), True),
                                      ("format", len(text), True)):
        labels = [("log_message", 0x12, 1, entry, 24),
                  ("printk", 0x12, 1, entry + 24, 4),
                  ("__start_ro_after_init", 0x10, 5, ro + 32 + cutoff, 0),
                  ("__end_ro_after_init", 0x10, 5, ro + 96, 0),
                  ("__end_rodata", 0x10, 5, ro + 128, 0)]
        if variant != "no-bound":
            labels.append(("__start_rodata", 0x10, 5, ro, 0))
        # X1 is written in the same block. Only a proven constant format
        # without conversions excludes it from the call.
        delta = ro + 32 - (entry + 4)
        struct.pack_into("<7I", data, entry, PUSH_LR, 0x10000000 | (delta >> 2) << 5,
                         0x528009A1, branch(entry + 12, entry + 24) | 0x80000000,
                         POP_LR, RET, RET)
        blob = bytearray(128)
        blob[32:32 + len(text)] = text.replace(b"ge", b"%d") if variant == "format" else text
        path.write_bytes(linked_elf(data, start, base, rodata=blob, extra_symbols=labels))
        for src in kernel_sources(neverd, [str(path)], base + entry, folder / "format.c"):
            calls = re.findall(r"^ +(?:.*?\b)?printk\((.*)\);", src, re.MULTILINE)
            assert len(calls) == 1 and ("," in calls[0]) == expected, (variant, src)
            assert "__builtin_trap" not in src, src


def check_btf_log_receiver(neverd, folder):
    # Identical machine paths can return printk's result or discard it.
    # Both arms jump into a shared epilogue. Neither the names nor the
    # apparent integer in X0 identify the wrapper's C return type.
    start, entry, log, unwind = 0x2000, 0x400, 0x600, 0x1000
    for elf, base in ((False, 0x380000), (True, 0x980000)):
        for variant in ("void", "int", "scalar", "duplicate", "rewrite", "alias", "homonym",
                        "absent", "restore", "narrow", "clobber", "recursive"):
            name = "report_state"
            words = [BTI, PUSH_LR, 0xB9400001, 0x34000081,  # LDR W1,[X0]; CBZ W1,+16
                     0x91002000, branch(entry + 20, log) | 1 << 31,
                     branch(entry + 24, entry + 36), 0x91004000,
                     branch(entry + 32, log) | 1 << 31]
            if variant == "rewrite":
                words.append(0x528004E0)  # MOV W0,#39
            words.extend((POP_LR, RET))
            if variant == "recursive":
                # A sibling pointer, not the incoming X1, survives a
                # recursive visit. Only the subsequent printk needs X1.
                words = [
                    0xA9BE7BFD, 0xA9014FF4,   # save FP/LR and X20/X19
                    0xF9400013, 0xB4000133,   # X19 = [X0]; CBZ X19,done
                    0xF9400674, 0xAA1303E0,   # X20 = [X19+8]; X0 = X19
                    branch(entry + 24, entry) | 1 << 31,
                    0x91004260, 0xAA1303E1,   # X0 = X19+16; X1 = X19
                    branch(entry + 36, log) | 1 << 31,
                    0xAA1403F3, 0xB5FFFF33,   # X19 = X20; CBNZ X19,loop
                    0xA9414FF4, 0xA8C27BFD, RET,
                ]
            if variant in ("restore", "narrow", "clobber"):
                # MOV X19,X0; MOV X0,X8; BL printk; MOV X0,X19.
                # A W0 restore or an overwritten carrier is not the receiver.
                words = [0xA9BF7BF3, 0xB9400001, 0x91002008, 0xAA0003F3, 0xAA0803E0]
                if variant == "clobber":
                    words.append(0xAA0803F3)  # MOV X19,X8
                restore = 0x2A1303E0 if variant == "narrow" else 0xAA1303E0
                words.extend((branch(entry + len(words) * 4, log) | 1 << 31,
                              restore, 0xA8C17BF3, RET))
            labels = [(name, 0x12, 1, entry, len(words) * 4), ("printk", 0x12, 1, log, 4)]
            if variant == "alias":
                labels.append(("second_name", 0x12, 1, entry, len(words) * 4))
            if variant == "homonym":
                labels.append((name, 0x12, 1, log - 4, 4))
            # Raw kallsyms publishes only one display name per unwind
            # owner. Other spellings must still veto an ambiguous match.
            frames = kernel_frame_table(unwind, [(entry, len(words) * 4), (log, 4)])
            symbols = [(at, "T" + n) for n, _, _, at, _ in labels]
            symbols.extend([(unwind, "R__eh_frame_start"),
                            (unwind + len(frames), "R__eh_frame_end")])
            data = make_image(start, extra_symbols=symbols)
            data[unwind:unwind + len(frames)] = frames
            struct.pack_into(f"<{len(words)}I", data, entry, *words)
            struct.pack_into("<2I", data, log - 4, RET, RET)
            # One pointer to a const record. Controls change only the
            # return type, pointee, or uniqueness of the definition.
            strings = b"\0state\0int\0" + name.encode() + b"\0"
            types = [1, 4 << 24, 24, 7, 1 << 24, 4, 0x01000020,
                     0, 10 << 24, 2 if variant == "scalar" else 1, 0, 2 << 24, 3,
                     0, 13 << 24 | 1, 2 if variant == "int" else 0, 0, 4,
                     11, 12 << 24 | 1, 5]
            if variant == "duplicate":
                types.extend([11, 12 << 24 | 1, 5])
            payload = struct.pack(f"<{len(types)}I", *types)
            table = (struct.pack("<HBB5I", 0xEB9F, 1, 0, 24, 0, len(payload),
                                 len(payload), len(strings)) + payload + strings)
            if variant == "absent":
                table = b""
            if elf:
                data = linked_elf(data, start, base, extra_symbols=labels, rodata=table,
                                  rodata_name=".BTF")
            else:
                data[0x1600:0x1600 + len(table)] = table
            path = folder / (variant + (".elf" if elf else ".Image"))
            path.write_bytes(data)
            opts = [str(path)]
            if not elf:
                opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
            for source in kernel_sources(neverd, opts, base + entry, folder / "report.c"):
                assert "__builtin_trap" not in source, (variant, source)
                assert re.search(r"(?m)^ +.*\bprintk\(", source), source
                decl = re.search(rf"^(\w+) {name}\(void\* \w+\) \{{", source, re.M)
                expect_void = variant in ("void", "restore", "recursive")
                assert decl and (decl[1] == "void") == expect_void, (variant, source)
                if variant == "recursive":
                    calls = re.findall(rf"(?m)^ +{name}\((.*)\);", source)
                    assert len(calls) == 1 and calls[0] and "," not in calls[0], source
                if variant == "rewrite":
                    assert re.search(r"\breturn (?:0x27|39);", source), source


def check_mmio_trace_calls(neverd, folder):
    # include/asm-generic/io.h: newer trace hooks take both the site and
    # the caller's return address. Don't drop X4 or invent a result from
    # a conditional call. Keep the version string fixed across both ABIs.
    entry, hook = 0x400, 0x580
    names = ("log_post_write_mmio", "log_write_mmio", "log_read_mmio", "log_post_read_mmio")
    for i, case in enumerate(("new", "old", "read", "after", "result", "width", "duplicate",
                              "pointer", "rewrite", "size", "value", "address", "wide",
                              "upper")):
        name = names[i] if i < len(names) else names[0]
        reading = name == "log_read_mmio"
        types, label, section = kvm_btf_records()
        types.extend((label("u8"), 1 << 24, 1, 8, 0, 9 << 24, 0, 0, 2 << 24, 4))
        args = ([] if reading else [2]) + [1 if case == "width" else 3,
                                           2 if case == "pointer" else 5, 2]
        if case != "old":
            args.append(2)
        types.extend((0, 13 << 24 | len(args), int(case == "result")))
        for arg in args:
            types.extend((0, arg))
        for _ in range(2 if case == "duplicate" else 1):
            types.extend((label(name), 12 << 24 | 1, 6))

        # STR W0,[X1]; CBZ W0,done. Set up the trace registers even in
        # the shorter case, where the last register is not an argument.
        setup = ([0x52800400, 0xD2800AA2, 0xD2800CC3] if reading else
                 [0xAA0103E2, 0x52800401, 0x2A0003E0, 0xD2800AA3, 0xD2800CC4])
        # The post-write call alone is not evidence for an unrelated store.
        store = {"size": 0x79000020, "value": 0xB9000023, "address": 0xB9000040}
        words = [BTI, PUSH_LR]
        if case in ("wide", "upper"):
            # MOV W8,#1 clears the upper half of the STR X8 value, unless
            # MOVK inserts a high bit that the trace does not report.
            words.append(0x52800028)
            if case == "upper":
                words.append(0xF2C00028)  # MOVK X8,#1,LSL #32
            words.append(0xF9000028)
            setup[1:3] = [0x52800801, 0x52800020]  # width=64, val=1
        else:
            words.append(store.get(case, 0xB9000020))
        guard = len(words)
        words.extend((0, *setup))
        words.append(branch(entry + 4 * len(words), hook) | 1 << 31)
        words[guard] = 0x34000000 | (len(words) - guard) << 5
        if case == "rewrite":
            words.append(0x528000E0)  # MOV W0,#7
        words.extend((POP_LR, RET))
        # A bare RET would also prove that the hook preserves X0.
        bodies = [(entry, "sample_access", words), (hook, name, [BTI, 0xAA0103E0, RET])]
        unwind = 0x1000
        frames = kernel_frame_table(unwind, [(pc, 4 * len(body)) for pc, _, body in bodies])
        bounds = [(unwind, "R__eh_frame_start"), (unwind + len(frames), "R__eh_frame_end")]
        for opts, base in kernel_body_pairs(folder, "mmio-" + case, bodies, version="6.6.0",
                                            data_symbols=bounds, btf=section()):
            if "--loader=binary" in opts:
                path = Path(opts[0])
                data = bytearray(path.read_bytes())
                data[unwind:unwind + len(frames)] = frames
                path.write_bytes(data)
            for src in kernel_sources(neverd, opts, base + entry, folder / "mmio.c"):
                valid = case not in ("result", "width", "duplicate", "pointer")
                decl = re.search(r"^(\w+) sample_access\([^)]*\) \{", src, re.M)
                assert decl and (decl[1] == "void") == (valid and case != "rewrite"), (case, src)
                observed = re.search(r"\bvolatile (?:u?int(?:32|64)_t|struct)\b", src)
                assert bool(observed) == (case in ("new", "rewrite", "wide")), (case, src)
                if valid:
                    assert "__builtin_trap" not in src, (case, src)
                    call = re.search(rf"^ +{name}\((.*)\);", src, re.M)
                    assert call and len(call[1].split(",")) == len(args), (case, src)
                if case == "rewrite":
                    assert re.search(r"\breturn (?:0x7|7);", src), src


def check_embedded_scalar_calls(neverd, folder):
    # The first call leaves its result in X0. Only the second declaration
    # says whether it consumes that value. Keep the first call either way.
    caller, query, done, btf = 0x800, 0x900, 0xa00, 0xc00
    base = 0x640000
    path = folder / "scalar-calls.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}",
            "--no-debug"]
    for uses_value in (False, True):
        table = scalar_btf([
            ("int", 1 << 24, 4, 0x01000020),
            (0, 13 << 24, 0), (0, 13 << 24, 1),
            (0, 13 << 24 | 1, 0, "value", 1),
            ("poll_once", 12 << 24 | 1, 2),
            ("get_status", 12 << 24 | 1, 3),
            ("signal_done", 12 << 24 | 1, 4 if uses_value else 2),
        ])
        symbols = [(caller, "Tpoll_once"), (query, "Tget_status"), (done, "Tsignal_done"),
                   (0xb00, "Tnext_func"), (btf, "D__start_rodata"), (btf, "R__start_BTF"),
                   (btf + len(table), "R__stop_BTF"), (btf + len(table), "D__end_rodata")]
        data = make_image(0x1800, extra_symbols=symbols, modern_kallsyms=True)
        data[btf:btf + len(table)] = table
        struct.pack_into("<5I", data, caller, PUSH_LR, branch(caller + 4, query) | 1 << 31,
                         branch(caller + 8, done) | 1 << 31, POP_LR, RET)
        struct.pack_into("<2I", data, query, 0x528000e0, RET)  # mov w0, #7
        struct.pack_into("<2I", data, done, 0x2a0003e8 if uses_value else BTI, RET)
        path.write_bytes(data)
        for src in kernel_sources(neverd, opts, base + caller, folder / "scalar-calls.c"):
            arg = "int32_t" if uses_value else "void"
            assert "int32_t get_status(void);" in src, src
            assert f"void signal_done({arg});" in src, src
            body = src.split("poll_once(", 1)[1]
            assert body.count("get_status()") == body.count("signal_done(") == 1, src
            assert ("signal_done();" in body) != uses_value, src
            assert "__builtin_trap" not in body, src


def check_btf_call_joins(neverd, folder):
    # A successful status and an optional cleanup both leave a physical
    # X0 in the epilogue. Only the caller's own declaration says it is void.
    entry, query, release, unwind = 0x800, 0xa00, 0xb00, 0x1000
    name = "finish_request"
    unframed = ("signed", "unsigned", "landing", "wrong-key", "alias", "homonym", "crossing")
    for case in ("void", "integer", "rewrite", "indirect", "wide", "duplicate", "absent",
                 *unframed):
        marked = case in unframed and case != "unsigned"
        pc = entry + (4 if marked else 0)
        words = [0xA9BF7BF3, 0xAA0003F3, 0xB9000401,  # save X19/LR; X19=X0; [X0+4]=W1
                 branch(pc + 12, query) | 1 << 31, 0x34000060,  # BL; CBZ W0,done
                 0xAA1303E0, branch(pc + 24, release) | 1 << 31]
        if case == "rewrite":
            words.append(0x528004E0)  # MOV W0,#39 on both paths
        if case == "indirect":
            words[4] = 0x34000080  # CBZ W0,done
            words[6:] = [0xF9400669, 0xD63F0120]  # LDR X9,[X19,#8]; BLR X9
        words.append(0xA8C17BF3)
        if case == "landing":
            words.insert(0, BTI)
        elif marked:
            words = [PACIASP, *words, 0xD50323FF if case == "wrong-key" else AUTIASP]
        words.append(RET)
        bodies = [(entry, name, words), (query, "read_request", [0xB9400000, RET]),
                  (release, "drop_request", [0xB900001F, RET])]
        frames = kernel_frame_table(unwind, [(at, len(body) * 4) for at, _, body in bodies])
        strings = b"\0int\0" + name.encode() + b"\0"
        types = [1, 1 << 24, 4, 0x01000020, 0, 2 << 24, 0,
                 0, 13 << 24 | 2, int(case == "integer"), 0, 2, 0,
                 2 if case == "wide" else 1, 5, 12 << 24 | 1, 3]
        if case == "duplicate":
            types.extend((5, 12 << 24 | 1, 3))
        payload = struct.pack(f"<{len(types)}I", *types)
        btf = (struct.pack("<HBB5I", 0xEB9F, 1, 0, 24, 0, len(payload),
                           len(payload), len(strings)) + payload + strings)
        if case == "absent":
            btf = b""
        # Without an FDE, an entry marker may establish the display name,
        # but it does not establish a range or a caller prototype.
        labels = [] if case in unframed else [
            (unwind, "R__eh_frame_start"), (unwind + len(frames), "R__eh_frame_end")]
        if case == "alias":
            labels.append((entry, "Tother_request"))
        if case == "homonym":
            labels.append((entry - 8, "T" + name))
        if case == "crossing":
            labels.append((entry + 16, "tinner_request"))
        for opts, base in kernel_body_pairs(folder, "join-" + case, bodies,
                                            btf=btf, data_symbols=labels):
            raw = "--loader=binary" in opts
            if case in unframed and not raw:
                continue
            if case in unframed:
                rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
                auto = [(r["name"], r["size"], r["name_origin"]) for r in rows
                        if int(r["addr"], 16) == base + entry]
                if marked and case != "alias":
                    assert auto == [(name, 0, "stated")], (case, auto)
                else:
                    assert auto == [(f"sub_{base + entry:X}", 0, "synthesized")], (case, auto)
            if raw and case not in unframed:
                path = Path(opts[0])
                data = bytearray(path.read_bytes())
                data[unwind:unwind + len(frames)] = frames
                path.write_bytes(data)
            for src in kernel_sources(neverd, opts, base + entry, folder / "join.c"):
                # Only the homonym has two locations for the BTF name.
                # A different spelling with no BTF record is not a second
                # definition, but must still veto signature recovery.
                decl = re.search(rf"^(\w+) {name}\((.*)\) \{{", src, re.M)
                expect_void = case in ("void", "signed")
                assert decl and (decl[1] == "void") == expect_void, (case, src)
                assert "__builtin_trap" not in src and "no recovered machine state" not in src, src
                read = rf"sub_{base + query:X}" if case in unframed else "read_request"
                drop = rf"sub_{base + release:X}" if case in unframed else "drop_request"
                assert re.search(rf"^ +.*\b{read}\(", src, re.M), src
                if case != "indirect":
                    assert re.search(rf"^ +.*\b{drop}\(", src, re.M), src
                if expect_void:
                    assert re.fullmatch(r"void\* \w+, int32_t \w+", decl[2]), src
                    assert not re.search(r"\breturn [^;]+;", src), src
                    assert re.search(r"\+ 4\).* = arg1;", src), src
                elif case in unframed:
                    assert re.search(r"\breturn [^;]+;", src), (case, src)
                if case == "rewrite":
                    assert re.search(r"\breturn (?:0x27|39);", src), src


def check_btf_record_cleanup(neverd, folder):
    # The fast exit leaves X0 alone. The release can leave a different
    # function's result, or the address of the field just examined.
    entry, release, unwind = 0x800, 0xa00, 0x1000
    name = "finish_record"
    for case in ("owner", "status", "field", "single", "integer", "rewritten",
                 "wide", "unused", "alias", "missing", "incomplete", "duplicate",
                 "notify", "unary", "collision", "other-result", "ambiguous"):
        types, label, section = kvm_btf_records()
        if case == "incomplete":
            types.extend((label("resource"), 4 << 24, 0))
        else:
            types.extend((label("resource"), 4 << 24 | 2, 16,
                          label("id"), 2, 0, label("state"), 2, 64))
        types.extend((0, 2 << 24, 3))
        notify = case in ("notify", "unary", "collision", "other-result", "ambiguous")
        single = case == "single" or notify
        status = case in ("status", "wide", "field")
        args = [4] if single else [1 if case in ("status", "field") else
                                   2 if case == "wide" else 4, 4]
        if case == "unused":
            args.append(4)
        types.extend((0, 13 << 24 | len(args), int(case == "integer")))
        for ident in args:
            types.extend((0, ident))
        for _ in range(2 if case == "duplicate" else 1):
            types.extend((label(name), 12 << 24 | 1, 5))
        if notify:
            # The release may notify a parameterless observer. The saved
            # receiver can still be in X0, but isn't an argument of that call.
            types.extend((0, 13 << 24 | int(case == "unary"), int(case == "other-result")))
            if case == "unary":
                types.extend((0, 4))
            for _ in range(2 if case == "ambiguous" else 1):
                types.extend((label("check_record"), 12 << 24, 7))
        # A leading record argument may be entirely unused. Keep X1 in
        # the second slot rather than shifting its dereference to X0.
        words = [PACIASP, 0xA9BF7BF3]  # save X19, LR
        if status:
            words.extend((0x3100401F, 0xAA0103F3))  # CMN W0,#16; X19=X1
        else:
            words.extend((0xF9400408 if single else 0xF9400428,
                          0xAA0003F3 if single else 0xAA0103F3))  # LDR X8,[Xn,#8]; X19=Xn
        check = len(words)
        words.append(0)
        if case == "field":
            words.extend((0x91002260, 0xF9400008, 0xB4000068))  # X0=&field; LDR; CBZ
        words.append(0xAA1303E0)
        words.append(branch(entry + 4 * len(words), release) | 1 << 31)
        words[check] = (0x54000001 if status else 0xB4000008) | (len(words) - check) << 5
        words.append(0xF900067F)  # STR XZR,[X19,#8]
        if case == "rewritten":
            words.append(0x528004E0)  # independently defined W0
        words.extend((0xA8C17BF3, AUTIASP, RET))
        helper = [0xB9400000, RET]
        if notify and case != "unary":
            helper = [0x52800020 if case == "other-result" else DSB, RET]
        bodies = [(entry, name, words), (release, "check_record", helper)]
        frames = kernel_frame_table(unwind, [(at, 4 * len(body)) for at, _, body in bodies])
        labels = [(unwind, "R__eh_frame_start"), (unwind + len(frames), "R__eh_frame_end")]
        aliases = ()
        if case == "alias":
            labels.append((entry, "Tother_record"))
            aliases = (("other_record", 0x12, 1, entry, 4 * len(words)),)
        if case == "collision":
            labels.append((release + 16, "Tcheck_record"))
            aliases = (("check_record", 0x12, 1, release + 16, 4),)
        for opts, base in kernel_body_pairs(folder, "record-" + case, bodies,
                                            btf=b"" if case == "missing" else section(),
                                            data_symbols=labels, elf_aliases=aliases):
            if "--loader=binary" in opts:
                path = Path(opts[0])
                data = bytearray(path.read_bytes())
                data[unwind:unwind + len(frames)] = frames
                path.write_bytes(data)
            for src in kernel_sources(neverd, opts, base + entry, folder / "record.c"):
                decl = re.search(r"^(\w+) \w+\(([^)]*)\) \{", src, re.M)
                bound = case in ("single", "owner", "status", "field") or notify
                assert decl and (decl[1] == "void") == bound, (case, src)
                if bound:
                    expected = (r"void\* \w+" if single else
                                (r"int32_t" if status else r"void\*") + r" \w+, void\* \w+")
                    assert re.fullmatch(expected, decl[2]), (case, src)
                    assert not re.search(r"\breturn [^;]+;", src), src
                    assert "no recovered" not in src, src
                    target = "check_record"
                    if case == "collision" and "--loader=binary" not in opts:
                        target += f"_{base + release:X}"
                    call = re.search(rf"^ +.*\b{target}\((.*)\);", src, re.M)
                    assert call, (case, src)
                    if notify:
                        decl = re.search(rf"\bvoid {target}\((?:void)?\)", src)
                        assert bool(decl) == (case == "notify"), (case, src)
                        if case in ("notify", "unary"):
                            assert bool(call[1]) == (case == "unary"), (case, src)
                if case == "rewritten":
                    assert re.search(r"\breturn (?:0x27|39);", src), src


def check_btf_checked_record(neverd, folder):
    # Pre-hardening list deletion calls the validator unconditionally.
    # Its success flag gates two stores, but is not the enclosing result.
    entry, validate, unwind = 0x800, 0xa00, 0x1000
    for case in ("void", "status", "rewrite", "scalar", "absent", "forward", "clobber",
                 "legacy", "newer", "conflict", "wrong-check", "legacy-clobber"):
        legacy = case in ("legacy", "newer", "conflict", "wrong-check", "legacy-clobber")
        name = "rproc_remove_subdev" if legacy else "unlink_resource"
        version = "5.10.0-android12-1" if case != "newer" else "5.10.0-android13-1"
        types, label, section = kvm_btf_records()
        types.extend((label("record"), 4 << 24 | 2, 16,
                      label("next"), 2, 0, label("prev"), 2, 64, 0, 2 << 24, 3,
                      0, 13 << 24 | 2, int(case in ("status", "conflict")),
                      0, 2 if case == "scalar" else 4, 0, 4,
                      label(name), 12 << 24 | 1, 5))
        words = [PACIASP, 0xA9BF7BF3]  # STP X19,LR,[SP,#-16]!
        if case in ("clobber", "legacy-clobber"):
            words.append(0xAA0203E1)  # X1 = X2, not the declared record
        words.extend((0xAA0103E0, 0xAA0103F3))  # X0 = X1; X19 = X1
        words.append(branch(entry + 4 * len(words), validate) | 1 << 31)
        if case != "forward":
            words.extend((0x36000080, 0xA9402269, 0xF9000528, 0xF9000109,
                          0xA9007E7F))  # TBZ W0,#0,clear; unlink; clear both
        if case == "rewrite":
            words.append(0x528004E0)
        words.extend((0xA8C17BF3, AUTIASP, RET))
        helper = "other_check" if case == "wrong-check" else "__list_del_entry_valid"
        bodies = [(entry, name, words), (validate, helper, [BTI, 0x52800020, RET])]
        frames = kernel_frame_table(unwind, [(at, 4 * len(body)) for at, _, body in bodies])
        labels = [(unwind, "R__eh_frame_start"), (unwind + len(frames), "R__eh_frame_end")]
        missing = case == "absent" or (legacy and case != "conflict")
        for opts, base in kernel_body_pairs(folder, "checked-" + case, bodies,
                                            version=version, btf=b"" if missing else section(),
                                            data_symbols=labels):
            if "--loader=binary" in opts:
                path = Path(opts[0])
                data = bytearray(path.read_bytes())
                data[unwind:unwind + len(frames)] = frames
                path.write_bytes(data)
            for src in kernel_sources(neverd, opts, base + entry, folder / "checked.c"):
                decl = re.search(rf"^(\w+) {name}\((.*)\) \{{", src, re.M)
                bound = case in ("void", "legacy")
                assert decl and (decl[1] == "void") == bound, (case, src)
                if case != "wrong-check":
                    assert re.search(r"\buint8_t __list_del_entry_valid\(", src), src
                if bound:
                    assert re.fullmatch(r"void\* \w+, void\* \w+", decl[2]), src
                    assert re.search(r"^ +.*\b__list_del_entry_valid\(.*arg1", src, re.M), src
                    assert "if (" in src and "return " not in src and "__builtin_trap" not in src, src


def check_legacy_list_release(neverd, folder):
    # The 5.10 Android 12 Image can have no BTF at all. A local name,
    # even with PAC, isn't enough to recover this inlined kref release.
    start, validate, notify, unwind = 0x800, 0xa00, 0xb00, 0x1000
    for case in ("release", "other", "no-callback", "no-list", "alias", "other-version",
                 "different-node", "different-receiver", "extra-input"):
        name = "unrelated_put" if case == "other" else "dma_device_put"
        version = "5.10.0-android13-1" if case == "other-version" else "5.10.0-android12-1"
        ops = [PACIASP, 0xA9BF7BF3, 0xAA0003F3, 0xB9400008, 0,
               0x91002260, branch(start + 24, validate) | 1 << 31,
               branch(start + 28, notify) | 1 << 31]
        if case != "no-callback":
            ops.extend((0xF9400E68, 0xB4000068, 0xAA1303E0, 0xD63F0100))
        if case == "different-node":
            ops[5] = 0x91002100  # add x0, x8, #8 (not a field of the saved receiver)
        if case == "different-receiver":
            ops[10] = 0xAA0803E0  # mov x0, x8 (not the saved receiver)
        if case == "extra-input":
            ops[3] = 0x2A0103E8  # mov w8, w1
        ops[4] = 0x34000008 | (len(ops) - 4) << 5
        ops.extend((0xA8C17BF3, AUTIASP, RET))
        helper = "other_check" if case == "no-list" else "__list_del_entry_valid"
        bodies = [(start, name, ops), (validate, helper, [BTI, 0x52800020, RET]),
                  (notify, "dma_channel_rebalance", [DSB, RET])]
        frames = kernel_frame_table(unwind, [(a, 4 * len(o)) for a, _, o in bodies])
        labels = [(unwind, "R__eh_frame_start"), (unwind + len(frames), "R__eh_frame_end")]
        aliases = ()
        if case == "alias":
            labels.append((start, "Tother_put"))
            aliases = (("other_put", 0x12, 1, start, 4 * len(ops)),)
        for opts, base in kernel_body_pairs(folder, "release-" + case, bodies,
                                            version=version, data_symbols=labels,
                                            elf_aliases=aliases):
            if "--loader=binary" in opts:
                path = Path(opts[0])
                data = bytearray(path.read_bytes())
                data[unwind:unwind + len(frames)] = frames
                path.write_bytes(data)
            for src in kernel_sources(neverd, opts, base + start, folder / "release.c"):
                decl = re.search(r"^(\w+) \w+\(([^)]*)\) \{", src, re.M)
                assert decl and (decl[1] == "void") == (case == "release"), (case, src)
                if case == "release":
                    assert re.fullmatch(r"void\* \w+", decl[2]), src
                    assert re.search(r"\bvoid dma_channel_rebalance\(void\)", src), src
                    assert re.search(r"^ +dma_channel_rebalance\(\);", src, re.M), src
                    assert "__builtin_trap" not in src and "return " not in src, src


def check_dma_rebalance(neverd, folder):
    # dma_device_put can be inlined. Selecting its observer alone must not
    # turn X0 left by a counter update into a parameter or a return value.
    entry, other, caller = 0x800, 0xA00, 0xC00
    words = [PACIASP, 0x528000E0, DSB, AUTIASP, RET]
    bodies = [(entry, "dma_channel_rebalance", words),
              (other, "dma_channel_rebalance_count", words),
              (caller, "notify_channels", [
                  PUSH_LR, 0x528000A0, branch(caller + 8, entry) | 1 << 31,
                  0x52800120, POP_LR, RET])]
    for opts, base in kernel_body_pairs(folder, "rebalance", bodies, version="6.1.0"):
        for pc in (entry, other, caller):
            for text in kernel_sources(neverd, opts, base + pc, folder / "rebalance.c"):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                if pc == entry:
                    assert re.search(r"^void dma_channel_rebalance\((?:void)?\) \{", text, re.M), text
                    assert not re.search(r"\breturn\s+[^;]", text) and "__dsb(" in text, text
                elif pc == other:
                    assert "return 7;" in text, text
                else:
                    assert re.search(r"^ +dma_channel_rebalance\(\);", text, re.M), text
                    assert "return 9;" in text, text


def check_hoisted_kernel_pointer(neverd, folder):
    # The loop keeps the pointer in a callee-saved register across two
    # calls. The caller never reads the object. A MOVZ/MOVK integer with
    # the same bits must remain an integer.
    entry, step, mask = 0x800, 0xC00, 0x1A60
    path = folder / "mask.Image"
    labels = [(entry, "Twalk_channels"), (step, "Tnext_available"),
              (mask, "dpossible_mask"), (mask + 8, "dafter_mask")]
    for base in (0, 0x641000):
        addr = base + mask
        for pointer in (True, False):
            image = make_image(0x1800, extra_symbols=labels)
            setup = ([0xB0000013, 0x91000273 | (mask & 4095) << 10] if pointer else
                     [0xD2800013 | (addr & 65535) << 5, 0xF2A00013 | (addr >> 16) << 5])
            words = [PACIASP, 0xA9BF7BF3, *setup, 0x12800000,
                     0xAA1303E1, branch(entry + 24, step) | 1 << 31,
                     0x7100101F, 0x540000A2,  # cmp w0,#4; b.hs out
                     0xAA1303E1, branch(entry + 40, step) | 1 << 31,
                     0x7100101F, 0x54FFFFA3,  # cmp w0,#4; b.lo loop
                     0xA8C17BF3, AUTIASP, RET]
            struct.pack_into(f"<{len(words)}I", image, entry, *words)
            struct.pack_into("<2I", image, step, 0x8B010000, RET)  # add x0,x0,x1
            path.write_bytes(image)
            opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
            for mode, text in enumerate(kernel_sources(neverd, opts, base + entry, folder / "mask.c")):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                if mode == 0:
                    assert (f"&g_{addr:X}_bytes[0]" in text) == pointer, text
                else:
                    assert ("original loaded image storage" in text) == pointer, text


def check_btf_x0_forwarders(neverd, folder):
    # Both casts and empty void routines can be just BTI; RET. Force X0
    # to change between the save and the cast so an omitted operand matters.
    caller, probe, leaf, unwind = 0x800, 0xA00, 0xB00, 0x1000
    for case in ("pointer", "reverse", "ret", "void", "narrow", "duplicate",
                 "absent", "alias", "rewrite", "indirect"):
        words = [0xA9BF7BF3, 0xAA0003F3, branch(caller + 8, probe) | 1 << 31,
                 0xAA1303E0, branch(caller + 16, leaf) | 1 << 31, 0xA8C17BF3, RET]
        if case == "indirect":
            words[4] = 0xD63F0260  # BLR X19, not the named leaf.
        code = [RET] if case == "ret" else [BTI, RET]
        if case == "rewrite":
            code.insert(1, 0x528004E0)  # MOV W0,#39
        bodies = [(caller, "read_error", words), (probe, "test_error", [0xD2800020, RET]),
                  (leaf, "address_word", code)]
        frames = kernel_frame_table(unwind, [(pc, 4 * len(b)) for pc, _, b in bodies])
        labels = [(unwind, "R__eh_frame_start"), (unwind + len(frames), "R__eh_frame_end")]
        if case == "alias":
            labels.append((leaf, "Tother_word"))
        strings = b"\0word\0address_word\0"
        width = 4 if case == "narrow" else 8
        arg, result = (1, 3) if case == "reverse" else (3, int(case != "void"))
        types = [1, 1 << 24, width, 1 << 24 | width * 8,  # 1 signed integer
                 0, 2 << 24, 0, 0, 10 << 24, 2,  # 2 pointer, 3 qualified
                 0, 13 << 24 | 1, result, 0, arg, 6, 12 << 24 | 1, 4]
        if case == "duplicate":
            types.extend((6, 12 << 24 | 1, 4))
        payload = struct.pack(f"<{len(types)}I", *types)
        btf = (struct.pack("<HBB5I", 0xEB9F, 1, 0, 24, 0, len(payload),
                           len(payload), len(strings)) + payload + strings)
        if case == "absent":
            btf = b""
        for opts, base in kernel_body_pairs(folder, "x0-" + case, bodies,
                                            btf=btf, data_symbols=labels):
            if "--loader=binary" in opts:
                path = Path(opts[0])
                data = bytearray(path.read_bytes())
                data[unwind:unwind + len(frames)] = frames
                path.write_bytes(data)
            elif case == "alias":
                continue  # The extra kallsyms alias exists only in Image.
            out = folder / "forward.c"
            typed = case in ("pointer", "reverse", "ret")
            ret, param = ("void*", "int64_t") if case == "reverse" else ("int64_t", "void*")
            definition = f"{ret} address_word({param} arg0) {{"
            for text in kernel_sources(neverd, opts, base + leaf, out):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                assert (definition in text) == (typed or case == "indirect"), (case, text)
                if typed:
                    assert re.search(r"return [^;]*\barg0\b[^;]*;", text), text
                if case == "rewrite":
                    assert re.search(r"return (?:0x27|39);", text), text
            for text in kernel_sources(neverd, opts, base + caller, out):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                assert re.search(r"(?m)^ +.*\btest_error\(", text), text
                if case == "indirect":
                    assert "address_word(" not in text and "raw_call" in text, text
                    continue
                actual = re.search(r"(?m)^ +.*\baddress_word\((.*)\)", text)
                assert actual and ("arg0" in actual[1]) == typed, (case, text)
                if typed:
                    assert f"{ret} address_word({param});" in text, text
            if typed:
                subprocess.run([neverd, "decompile", *opts, f"--func={base + caller:#x}",
                                "--callees", "-o", str(out)], check=True)
                text = out.read_text()
                assert definition in text and re.search(
                    r"(?m)^ +.*\baddress_word\(.*\barg0\b", text), text


def check_btf_volatile_reads(neverd, folder):
    # An early return can leave this load's value unused. Only a qualifier
    # on the exact pointee makes the load observable on that path.
    pc, unwind = 0x800, 0x1000
    name = "sample_state"
    for case in ("pointee", "pointer", "indirect", "small", "changed", "changed-low",
                 "unknown", "absent", "duplicate", "alias", "unused", "offset", "outside",
                 "wide", "repeated"):
        load = 0xB9400428 if case in ("offset", "outside") else 0xB9400028
        # Replacing either X1 or W1 loses the incoming address.
        prefix = {"changed": 0xAA0203E1, "changed-low": 0x2A0203E1,
                  "repeated": load}.get(case, NOP)
        # LDR W8,[X1]; CBNZ W0,done; STR W8,[X2]; done: RET
        words = [prefix, load, 0x35000040, NOP if case == "unused" else 0xB9000048, RET]
        frames = kernel_frame_table(unwind, [(pc, 4 * len(words))])
        labels = [(unwind, "R__eh_frame_start"), (unwind + len(frames), "R__eh_frame_end")]
        if case == "alias":
            labels.append((pc, "Tother_sample"))
        strings = b"\0state\0" + name.encode() + b"\0"
        size = 2 if case == "small" else (4 if case == "outside" else 8)
        arg = {"pointer": 7, "indirect": 8, "unknown": 2}.get(case, 5)
        width = 16 if case == "wide" else 4  # int128 consumes both X0 and X1
        types = [
            1, 1 << 24, width, width * 8,     # 1: unsigned
            1, 5 << 24 | 1, size, 0, 11, 0,   # 2: union state
            0, 9 << 24, 2,                    # 3: volatile state
            0, 10 << 24, 3,                   # 4: const volatile state
            0, 2 << 24, 4,                    # 5: const volatile state *
            0, 2 << 24, 2,                    # 6: state *
            0, 9 << 24, 6,                    # 7: state *volatile
            0, 2 << 24, 5,                    # 8: const volatile state **
            0, 13 << 24 | 3, 0, 0, 1, 0, arg, 0, 6,
            7, 12 << 24 | 1, 9,
            1, 1 << 24, size, size * 8,       # 11: union member
        ]
        if case == "duplicate":
            types.extend((7, 12 << 24 | 1, 9))
        payload = struct.pack(f"<{len(types)}I", *types)
        btf = (struct.pack("<HBB5I", 0xEB9F, 1, 0, 24, 0, len(payload),
                           len(payload), len(strings)) + payload + strings)
        for opts, base in kernel_body_pairs(folder, "read-" + case, [(pc, name, words)],
                                            btf=b"" if case == "absent" else btf,
                                            data_symbols=labels):
            if "--loader=binary" in opts:
                path = Path(opts[0])
                data = bytearray(path.read_bytes())
                data[unwind:unwind + len(frames)] = frames
                path.write_bytes(data)
            elif case == "alias":  # data_symbols are raw kallsyms only
                continue
            for src in kernel_sources(neverd, opts, base + pc, folder / "read.c"):
                expected = {"pointee": 1, "unused": 1, "offset": 1, "repeated": 2}.get(case, 0)
                loads = [line for line in src.splitlines() if re.search(r"\bvolatile\b", line)]
                assert len(loads) == expected, (case, src)
                for line in loads:
                    assert "arg1" in line and "int32_t" in line, (case, src)
                assert "__builtin_trap" not in src and "no recovered machine state" not in src, src


def check_btf_record_results(neverd, folder):
    # Both shapes leave an unrelated call result in X0. The first body
    # forwards a result area to an ordinary helper; the other initializes
    # it before a call. Neither the name nor a bare X8 read is a contract.
    entry, read, fill, unwind = 0x800, 0xA00, 0xB00, 0x1000
    name = "make_sample"
    for case in ("forward", "initialize", "partial", "status", "small", "pointer",
                 "unused", "duplicate", "alias", "absent", "system", "scratch", "writer",
                 "writer-hole", "writer-overlap", "writer-status", "writer-unused",
                 "writer-base", "writer-argument", "writer-result", "writer-size", "writer-const"):
        writer = case.startswith("writer")
        words = [0xA9BF7BF3, 0xAA0803F3]  # STP X19,LR; MOV X19,X8
        if case in ("system", "scratch"):
            words.insert(1, 0xD5384108 if case == "scratch" else 0xD5384109)  # MRS X8/X9,SP_EL0
        if case in ("initialize", "partial"):
            words.append(0xA9000100)  # STP X0,X0,[X8]
            if case == "initialize":
                words.append(0xF9000900)  # STR X0,[X8,#16]
        words.append(branch(entry + len(words) * 4, read) | 1 << 31)
        if case not in ("initialize", "partial"):
            words.append(0xAA1303E1 if case != "unused" else 0xAA1F03E1)
            words.append(branch(entry + len(words) * 4, fill) | 1 << 31)
        if case == "status":
            words.append(0x528004E0)  # real W0 overwrite
        words.extend((0xA8C17BF3, RET))
        bodies = [(entry, name, words), (read, "get_sample", [0x91000400, RET]),
                  (fill, "fill_sample", [0xA9000020, 0xF9000820, 0x52800040, RET])]
        if writer:
            # Save the scalar, borrow W0 for arithmetic, then fill the
            # record using a pair followed by a single store.
            leaf = [0xAA0003E8, 0x528002E0, 0x8B000108, 0xA9002028, 0xF9000828, RET]
            if case == "writer-hole":
                leaf[3] = 0xF9000028  # STR X8,[X1]
            if case == "writer-overlap":
                leaf.insert(-2, 0xF9000428)  # STR X8,[X1,#8] repeats a pair member
            if case == "writer-status":
                leaf.insert(-1, 0x52800040)  # MOV W0,#2
            if case == "writer-unused":
                leaf[2] = 0x8B080108  # ADD X8,X8,X8 (W0 not consumed)
            if case == "writer-base":
                leaf.insert(3, 0x91002021)  # ADD X1,X1,#8
            if case == "writer-argument":
                leaf[2] = 0x8B000048  # ADD X8,X2,X0 (extra input)
            bodies[2] = (fill, "fill_sample", leaf)
        frames = kernel_frame_table(unwind, [(a, 4 * len(w)) for a, _, w in bodies])
        labels = [(unwind, "R__eh_frame_start"), (unwind + len(frames), "R__eh_frame_end")]
        if case == "alias":
            labels.append((entry, "Tother_sample"))
        strings = b"\0word\0" + name.encode() + b"\0"
        count = 2 if case == "small" else 3
        types = [1, 1 << 24, 8, 64, 0, 4 << 24 | count, count * 8]
        for index in range(count):
            types.extend((0, 1, 64 * index))
        types.extend((0, 2 << 24, 2, 0, 13 << 24 | 1, 3 if case == "pointer" else 2,
                      0, 1, 6, 12 << 24 | 1, 4))
        if case == "duplicate":
            types.extend((6, 12 << 24 | 1, 4))
        if writer:
            at = len(strings)
            strings += b"fill_sample\0"
            if case == "writer-size":
                types[6] = 32
            types.extend((0, 13 << 24 | 2, int(case == "writer-result"), 0, 1, 0, 3,
                          at, 12 << 24 | 1, 6))
            if case == "writer-const":
                # Preserve the result record, qualify only the helper's pointee.
                types[-4] = 9
                types.extend((0, 10 << 24, 2, 0, 2 << 24, 8))
        payload = struct.pack(f"<{len(types)}I", *types)
        btf = (struct.pack("<HBB5I", 0xEB9F, 1, 0, 24, 0, len(payload),
                           len(payload), len(strings)) + payload + strings)
        for opts, base in kernel_body_pairs(folder, "record-" + case, bodies,
                                            btf=b"" if case == "absent" else btf,
                                            data_symbols=labels):
            if "--loader=binary" in opts:
                path = Path(opts[0])
                data = bytearray(path.read_bytes())
                data[unwind:unwind + len(frames)] = frames
                path.write_bytes(data)
            elif case == "alias":
                continue
            if writer:
                for src in kernel_sources(neverd, opts, base + fill, folder / "writer.c"):
                    decl = re.search(r"^(\w+) fill_sample\((.*)\) \{", src, re.M)
                    assert decl and (decl[1] == "void") == (case == "writer"), (case, src)
                    assert "__builtin_trap" not in src and "no recovered" not in src, src
                    if case == "writer":
                        assert re.fullmatch(r"uint64_t \w+, void\* \w+", decl[2]), src
                if case != "writer":
                    continue
            for src in kernel_sources(neverd, opts, base + entry, folder / "record.c"):
                if writer:
                    assert re.search(r"\bvoid fill_sample\(", src), src
                decl = re.search(rf"^.*\b(\w+) {name}\(.*\) \{{", src, re.M)
                record = writer or case in ("forward", "initialize", "system")
                assert decl and (decl[1] == "void") == record, (case, src)
                assert "__builtin_trap" not in src and "no recovered machine state" not in src, src
                assert re.search(r"^ +.*\bget_sample\(", src, re.M), src
                if record:
                    assert f"neverd_x8_body_{name}" in src, src
                    assert not re.search(r"^ +return [^;]+;", src, re.M), src
                if case in ("forward", "system"):
                    assert re.search(r"^ +.*\bfill_sample\(", src, re.M), src


def check_btf_guarded_returns(neverd, folder):
    # One exit carries untouched X0, the others leave distinct call results.
    # The unsigned mask proves the status width only if no other path reads
    # the original register or forwards it to a callee.
    entry, first, second, unwind = 0x800, 0xA00, 0xB00, 0x1000
    name = "finish_event"
    for case in ("half", "byte", "wrong-mask", "wide", "signed", "later", "forward",
                 "same", "indirect", "unused", "rewrite", "integer", "unknown",
                 "absent", "duplicate", "alias", "delayed", "clobbered",
                 "unary", "two-args", "target-alias", "target-duplicate", "after-call"):
        mask = 0x12001C28 if case in ("byte", "wrong-mask") else 0x12003C28
        target_btf = case in ("unary", "two-args", "target-alias", "target-duplicate", "after-call")
        words = [0xA9BF7BF3, 0xB9400042, mask, 0x7100051F, 0]  # load W2; mask W1; CMP W8,#1
        if case == "wide":
            words[2] = 0x2A0103E8  # MOV W8,W1
        if case in ("delayed", "clobbered"):
            # The save is reached through another edge with/without X0 intact.
            words.extend((0x2A0203E9 if case == "delayed" else 0xAA1F03E0,
                          0x34000042, 0x2A0203EA))  # CBZ W2,save; MOV W10,W2
        words.append(0xAA1F03F3 if case == "unused" else 0xAA0003F3)  # X19=XZR or X0
        select = len(words)
        words.append(0)
        # A unary target does not consume a still-live W1. An unknown target may.
        write = NOP if case == "forward" or target_btf else 0x52800041
        words.append(0x2A0103E1 if case == "later" else write)  # MOV W1,W1 or W1=2
        words.append(branch(entry + len(words) * 4, first) | 1 << 31)
        if case == "after-call":
            words.append(0x2A0103E9)  # read W1 after the first BL
        skip = len(words)
        words.extend((0, 0x52800061))  # B done; W1=3
        target = first if case == "same" else second
        words.append(0xD63F0260 if case == "indirect" else
                     branch(entry + len(words) * 4, target) | 1 << 31)
        if case == "rewrite":
            words.append(0x528004E0)  # MOV W0,#39
        words[4] = 0x54000008 | (len(words) - 4) << 5  # B.HI done
        words[select] = 0x34000002 | (skip + 1 - select) << 5  # CBZ W2,second arm
        words[skip] = branch(entry + skip * 4, entry + len(words) * 4)
        words.extend((0xA8C17BF3, RET))
        bodies = [(entry, name, words), (first, "record_status", [0xB9000001, 0x52800160, RET]),
                  (second, "queue_event", [0xB9000401, 0x52800180, RET])]
        if target_btf and case != "two-args":
            bodies[1] = (first, "record_status", [0xB9400000, RET])  # LDR W0,[X0]
        frames = kernel_frame_table(unwind, [(pc, len(body) * 4) for pc, _, body in bodies])
        labels = [(unwind, "R__eh_frame_start"), (unwind + len(frames), "R__eh_frame_end")]
        if case == "alias":
            labels.append((entry, "Tother_event"))
        if case == "target-alias":
            labels.append((first, "tother_status"))
        strings = b"\0state\0" + name.encode() + b"\0"
        size = 1 if case == "byte" else 2
        types = [1, 1 << 24, size, (int(case == "signed") << 24) | size * 8, 0, 2 << 24, 0,
                 0, 13 << 24 | 3, int(case == "integer"), 0, 2, 0, 1, 0,
                 4 if case == "unknown" else 2, 7, 12 << 24 | 1, 3]
        if case == "unknown":
            types.extend((0, 4 << 24, 8))  # unsupported aggregate parameter
        if case == "duplicate":
            types.extend((7, 12 << 24 | 1, 3))
        if target_btf:
            at = len(strings)
            strings += b"record_status\0"
            count = 2 if case == "two-args" else 1
            types.extend((1, 4 << 24, 4, 0, 2 << 24, 5,  # struct state; pointer
                          0, 13 << 24 | count, 1, 0, 6))  # prototype
            if count == 2:
                types.extend((0, 1))
            types.extend((at, 12 << 24 | 1, 7))
            if case == "target-duplicate":
                types.extend((at, 12 << 24 | 1, 7))
        payload = struct.pack(f"<{len(types)}I", *types)
        btf = (struct.pack("<HBB5I", 0xEB9F, 1, 0, 24, 0, len(payload),
                           len(payload), len(strings)) + payload + strings)
        for opts, base in kernel_body_pairs(folder, "guard-" + case, bodies,
                                            btf=b"" if case == "absent" else btf,
                                            data_symbols=labels):
            if "--loader=binary" in opts:
                path = Path(opts[0])
                data = bytearray(path.read_bytes())
                data[unwind:unwind + len(frames)] = frames
                path.write_bytes(data)
            elif case in ("alias", "target-alias"):  # data_symbols are raw kallsyms only
                continue
            for src in kernel_sources(neverd, opts, base + entry, folder / "guard.c"):
                decl = re.search(rf"^(\w+) {name}\((.*)\) \{{", src, re.M)
                expect_void = case in ("half", "byte", "delayed", "unary")
                assert decl and (decl[1] == "void") == expect_void, (case, src)
                assert "__builtin_trap" not in src and "no recovered machine state" not in src, src
                if expect_void:
                    assert re.fullmatch(rf"void\* \w+, uint{size * 8}_t \w+, void\* \w+", decl[2]), src
                    assert not re.search(r"\breturn [^;]+;", src), src
                    for callee in ("record_status", "queue_event"):
                        assert re.search(rf"^ +.*\b{callee}\(", src, re.M), src
                if case == "rewrite":
                    assert re.search(r"\b(?:0x27|39);", src), src


def check_guarded_scalar_observer(neverd, folder):
    # The shared RET is reached with incoming X0 or a helper's result.
    # W0 is used only on the work arm, not in the entry block.
    entry, helper, unwind = 0x800, 0xC00, 0x1000
    name = "observe_event"
    for case in ("byte", "half", "signed", "width", "late-read", "forward",
                 "rewrite", "int", "duplicate", "absent", "delayed-pac",
                 "arm-extra", "arm-local"):
        late = case == "delayed-pac"
        mask = 0x12003C0A if case == "half" else 0x12001C0A
        words = [BTI] if late else [PACIASP, PUSH_LR]
        words += [0xD5384108, 0xB9400909]  # MRS X8,SP_EL0; LDR W9,[X8,#8]
        guard = len(words)
        words += [0, mask, 0xB9000D0A]  # AND W10,W0,#mask; STR W10,[X8,#12]
        if late:
            words.extend((PACIASP, PUSH_LR))
        if case == "late-read":
            words.append(0xF9001100)  # STR X0,[X8,#32]
        if case == "arm-local":
            words.append(0x52800361)  # MOV W1,#27
        if case in ("arm-extra", "arm-local"):
            words.append(0xF9001101)  # STR X1,[X8,#32]
        if case != "forward":
            words.append(0x91004100)  # ADD X0,X8,#16
        words.extend((branch(entry + len(words) * 4, helper) | 1 << 31, POP_LR, AUTIASP))
        end = len(words) - (0 if late else 2)
        words[guard] = 0x34000009 | (end - guard) << 5  # CBZ W9,done
        if case == "rewrite":
            words.append(0x52800120)  # MOV W0,#9 on both paths
        words.append(RET)
        bodies = [(entry, name, words), (helper, "write_stamp", [0xF900001F, RET])]
        frames = kernel_frame_table(unwind, [(pc, len(b) * 4) for pc, _, b in bodies])
        labels = [(unwind, "R__eh_frame_start"), (unwind + len(frames), "R__eh_frame_end")]
        size = 2 if case in ("width", "half") else 1
        strings = b"\0event\0" + name.encode() + b"\0"
        types = [1, 1 << 24, size, int(case == "signed") << 24 | size * 8,
                 0, 13 << 24 | 1, int(case == "int"), 0, 1, 7, 12 << 24 | 1, 2]
        if case == "duplicate":
            types.extend((7, 12 << 24 | 1, 2))
        payload = struct.pack(f"<{len(types)}I", *types)
        btf = (struct.pack("<HBB5I", 0xEB9F, 1, 0, 24, 0, len(payload),
                           len(payload), len(strings)) + payload + strings)
        for opts, base in kernel_body_pairs(folder, "scalar-" + case, bodies,
                                            btf=b"" if case == "absent" else btf,
                                            data_symbols=labels):
            if "--loader=binary" in opts:
                path = Path(opts[0])
                image = bytearray(path.read_bytes())
                image[unwind:unwind + len(frames)] = frames
                path.write_bytes(image)
            for src in kernel_sources(neverd, opts, base + entry, folder / "scalar.c"):
                decl = re.search(rf"^(\w+) {name}\((.*)\) \{{", src, re.M)
                observed = case in ("byte", "half", "delayed-pac", "arm-local")
                assert decl, (case, src)
                # An independent analysis can infer void even when the
                # callee consumes the unmasked word. Never narrow that input.
                narrow = re.match(r"uint(?:8|16)_t\b", decl[2])
                assert bool(narrow) == observed, (case, src)
                if case == "arm-extra":
                    assert len(decl[2].split(",")) == 2, src
                if observed:
                    assert decl[1] == "void", src
                    assert re.fullmatch(rf"uint{size * 8}_t \w+", decl[2]), src
                    assert "__builtin_trap" not in src and not re.search(r"\breturn [^;]", src), src
                    assert re.search(r"^ +.*\bwrite_stamp\(", src, re.M), src
                if case == "rewrite":
                    assert "return 9;" in src, src


def check_repeated_table_start(neverd, folder):
    """Bounds and a rematerialized cursor must refer to the same storage."""
    entry, table, start = 0x400, 0x1C00, 0x2600
    end = table + 24
    # The control path checks the span with X9 then materializes its
    # start again in X10. The loop uses the same X8 limit as the guard.
    def address(reg, off):
        return 0xB0000000 | reg, 0x91000000 | (off & 0xFFF) << 10 | reg << 5 | reg

    words = (0xB40001C0, *address(8, end), *address(9, table),
             0xEB08013F, 0x54000102, *address(10, table), 0xF940014B,
             0x8B0B0000, 0x9100214A, 0xEB08015F, 0x54FFFF83, RET)
    single = entry + 4 * len(words)
    for prefix, base in (("__pi_", 0x49A000), ("__", 0x760000)):
        labels = [(entry, "Tsum_table"), (single, "Ttable_address"),
                  (single + 12, "Tnext"),
                  (0x1200, "R__start_rodata"), (table, "r" + prefix + "relr_start"),
                  (end, "r" + prefix + "relr_end"), (end + 8, "R__end_rodata")]
        data = make_image(start, extra_symbols=labels)
        struct.pack_into("<Q", data, 16, len(data))  # Linux Image size
        struct.pack_into(f"<{len(words)}I", data, entry, *words)
        struct.pack_into("<3I", data, single, *address(0, table), RET)
        struct.pack_into("<3Q", data, table, 0xFFFF800012001240, 5, 3)
        path = folder / "table-start.Image"
        path.write_bytes(data)
        opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
        for mode, text in enumerate(kernel_sources(neverd, opts, base + entry, folder / "table.c")):
            assert "__builtin_trap" not in text, text
            if not mode:
                assert prefix + "relr_start" not in text, text
                refs = re.findall(r"&(\w+)_bytes\[(\d+)\]", text)
                assert len({n for n, _ in refs}) == 1, text
                assert {int(off) for _, off in refs} == {0, 24}, text
        # In isolation there is no local walk; the linker owns the symbol.
        output = folder / "table-address.c"
        subprocess.run([neverd, "export", "--format=decompile", *opts,
                        f"--func={base + single:#x}", "-o", str(output)], check=True)
        assert f'__asm__("{prefix}relr_start")' in output.read_text()


def check_packed_log_strings(neverd, folder):
    # Index a proven four-slot RELR table, preserving suffix aliasing.
    # The linked base belongs to make_image's kallsyms table; the supplied
    # load bases deliberately do not coincide with it.
    start, entry, log, frame = 0x2600, 0x400, 0x600, 0x2000
    ro, table, text, packed = 0x1200, 0x1240, 0x1280, 0x1C00
    link = 0xFFFF800012000000
    # Mutability is an interval property: a NUL or a later table slot
    # can be boot-written even if the object starts in constant storage.
    mutable = {"format": (ro, ro + 16), "table": (table, table + 32),
               "suffix": (text + 8, text + 16), "adjacent": (ro + 32, table)}
    for case in ("valid", "legacy", "spill", "reload", "missing", "duplicate", "orphan",
                 "scalar", "mixed", *mutable):
        prefix = "__" if case == "legacy" else "__pi_"
        base = 0x490000 if case == "legacy" else 0x320000
        # AND X9,X0,#3; ADR X8,table; LDR X1,[X8,X9,LSL #3]; ADR X0,ro.
        words = [PUSH_LR, 0x92400409, 0x10000008 | (table - entry - 8) << 3,
                 0xF8697901, 0x10000000 | (ro - entry - 16) << 3]
        if case == "mixed":
            words.append(0x39401C22)  # LDRB W2,[X1,#7]
        logger = [RET]
        fmt = b"%p" if case == "scalar" else b"%s %c" if case == "mixed" else b"%s"
        if case in ("spill", "reload"):
            # Eight scalar arguments, then a pointer at [SP,#8]. Keep
            # the outgoing store even if the call also names its value.
            # LDP X8,X9,[SP]; ADD X0,X9,X8: the callee consumes both slots.
            logger = [0xA94027E8, 0x8B080120, RET]
            fmt = b"%c" * 8 + b"%s"
            words = [0xD10083FF, 0xA9017BFD, 0x910043FD, 0x92400409,
                     0x10000008 | (table - entry - 16) << 3, 0xF869790A,
                     0xF90007EA, 0x5280080B, 0xB90003EB]
            words.extend(0x52800800 | reg for reg in range(1, 8))
            words.extend((0x10000000 | (ro - entry - 64) << 3,
                          branch(entry + 68, log) | 1 << 31))
            if case == "reload":
                words.extend((0xF94007E8, 0x39401D00))  # LDR X8,[SP,#8]; LDRB W0,[X8,#7]
            words.extend((0xA9417BFD, 0x910083FF, RET))
        else:
            words.extend((branch(entry + len(words) * 4, log) | 1 << 31, POP_LR, RET))
        frames = kernel_frame_table(frame, [(entry, len(words) * 4), (log, len(logger) * 4)])
        labels = [(entry, "Tlog_kind"), (log, "Tprintk"),
                  (frame, "R__eh_frame_start"), (frame + len(frames), "R__eh_frame_end"),
                  (ro, "R__start_rodata"), (table, "rdescriptions"),
                  (table + 32, "rstrings"), (text + 32, "R__end_rodata"),
                  (packed, "r" + prefix + "relr_start"), (packed + 16, "r" + prefix + "relr_end")]
        if case == "duplicate":
            labels.append((packed + 8, "r" + prefix + "relr_start"))
        if case in mutable:
            begin, end = mutable[case]
            labels.extend(((begin, "D__start_ro_after_init"), (end, "D__end_ro_after_init")))
        data = make_image(start, extra_symbols=labels)
        struct.pack_into("<Q", data, 16, 0x4000)
        data[frame:frame + len(frames)] = frames
        struct.pack_into(f"<{len(words)}I", data, entry, *words)
        struct.pack_into(f"<{len(logger)}I", data, log, *logger)
        data[ro:ro + len(fmt)] = fmt
        strings = b"alpha\0beta\0"
        data[text:text + len(strings)] = strings
        struct.pack_into("<4Q", data, table, *(link + text + i for i in (0, 1, 6, 0)))
        # An anchor and a bitmap describing the remaining contiguous words.
        struct.pack_into("<QQ", data, packed, 1 if case == "orphan" else link + table,
                         0xB if case == "missing" else 0xF)
        path = folder / (case + ".Image")
        path.write_bytes(data)
        opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
        for mode, source in enumerate(kernel_sources(neverd, opts, base + entry, folder / "relr.c")):
            assert "__builtin_trap" not in source and "printk(" in source, (case, source)
            if mode == 0:
                slots = next((line for line in source.splitlines() if ".w = {" in line), "")
                refs = re.findall(r"\(uintptr_t\)&(\w+)\[(\d+)\]", slots)
                if case in ("valid", "legacy", "spill", "adjacent"):
                    assert len(refs) == 4 and refs[0] == refs[3], (case, source)
                    assert refs[1] == (refs[0][0], str(int(refs[0][1]) + 1)), (case, slots)
                else:
                    assert not refs, (case, source)


def check_padded_forwarders(neverd, folder):
    # A wrapper inspects W3 only. Its alignment placeholders for X0-X2
    # don't say whether it passes the caller's X4-X6 through the BL. Put
    # independent consumers past the ordinary transitive read budget.
    start, entry, frame = 0x4000, 0x400, 0x3000
    cases = ["through"] * 33 + ["short", "overwrite", "indirect"]
    # These slots also land after the budget. A true direct jump must
    # expose its target's own body, even with a parameter hole, but the
    # subsequent consumer still needs a real read of the missing word.
    widths = {"veneer": 7, "landing": 3, "store": 2, "prefix": 3,
              "result": 3, "setup": 1, "erased": 0, "hole": 3,
              "pass": 1, "adjust": 1}
    cases.extend(widths)
    bodies, caller = [], [PUSH_LR]
    for i, case in enumerate(cases):
        site = 0x1000 + 0x80 * i
        consumer = site + 0x40
        setup = [PUSH_LR]
        if case == "overwrite":
            setup.append(0xD2801544)  # MOV X4,#170; not live-in
        words = {"short": 4, "overwrite": 5}.get(case, 7)
        callee = [0x8B000000 | r << 16 for r in range(1, words)] + [RET]
        call = branch(site + 4 * (1 + len(setup)), consumer) | 1 << 31
        if case == "indirect":
            call = 0xD63F0100  # BLR X8, no direct consumer
        test = 0x35000003 | (len(setup) + 4) << 5  # CBNZ W3,early
        wrapper = [test, *setup, call, POP_LR, RET, 0x92800000, RET]  # early: return -1
        if case in widths:
            wrapper = [BTI, branch(site + 4, consumer)]
            callee = [0x8B010000, 0x8B020000, RET]  # return X0 + X1 + X2
            if case == "veneer":
                wrapper = [branch(site, consumer)]
                callee = [0x8B000000 | r << 16 for r in range(1, 7)] + [RET]
            elif case == "landing":
                callee = [0x8B020020, RET]  # return X1 + X2
            elif case == "store":
                callee = [0xF9000020, RET]  # STR X0,[X1]
            elif case == "prefix":
                wrapper[0] = 0x91004000  # ADD X0,X0,#16
            elif case == "result":
                # ADD W0,W0,#1 after the call cannot define its input.
                wrapper = [PUSH_LR, branch(site + 4, consumer) | 1 << 31,
                           0x11000400, POP_LR, RET]
            elif case == "hole":
                wrapper = [PUSH_LR, branch(site + 4, consumer) | 1 << 31, POP_LR, RET]
                callee = [0x8B020020, RET]  # X1 + X2, no local read of X0
            elif case in ("pass", "adjust"):
                # Two wrappers share a unary consumer. Adjusting X0 in
                # one wrapper cannot demand an X1 read in the other.
                target = consumer if case == "pass" else consumer - 0x80
                setup = [PUSH_LR]
                if case == "adjust":
                    setup.append(0x91004000)  # ADD X0,X0,#16
                wrapper = [*setup, branch(site + 4 * len(setup), target) | 1 << 31,
                           POP_LR, RET]
                callee = [0xF9400000, RET]  # LDR X0,[X0]
            elif case == "setup":
                # The veneer reaches a wrapper that sets X1. Only X0
                # comes from the caller. The second hop isn't a veneer.
                target = consumer + 0x20
                callee = [0xD2800021, branch(consumer + 4, target)]  # MOV X1,#1
                bodies.append((target, f"add_{i}", [0x8B010000, RET]))
            elif case == "erased":
                callee = [0x52800000, RET]  # MOV W0,#0
        bodies.append((site, f"wrapper_{i}", wrapper))
        if case != "adjust":
            bodies.append((consumer, f"sum_{i}", callee))
        caller.extend(0xD2800000 | (0 if r == 3 else 0xA0 + r) << 5 | r for r in range(7))
        caller.append(branch(entry + 4 * len(caller), site) | 1 << 31)
    bodies.insert(0, (entry, "run_wrappers", [*caller, POP_LR, RET]))
    bodies.sort()
    frames = kernel_frame_table(frame, [(pc, 4 * len(code)) for pc, _, code in bodies])
    labels = [(frame, "R__eh_frame_start"), (frame + len(frames), "R__eh_frame_end")]
    labels.extend((pc, "T" + name) for pc, name, _ in bodies)
    data = make_image(start, extra_symbols=labels)
    struct.pack_into("<Q", data, 16, 0x8000)
    data[frame:frame + len(frames)] = frames
    for pc, _, code in bodies:
        struct.pack_into(f"<{len(code)}I", data, pc, *code)
    path = folder / "forward.Image"
    path.write_bytes(data)
    opts = [str(path), "--loader=binary", "--processor=aarch64"]
    for source in kernel_sources(neverd, opts, entry, folder / "forward.c"):
        calls = [line for line in source.splitlines()
                 if line.startswith(" ") and "wrapper_" in line]
        assert len(calls) == len(cases) and "__builtin_trap" not in source, source
        for i, (case, call) in enumerate(zip(cases, calls)):
            assert f"wrapper_{i}(" in call, call
            words = widths.get(case, 7 if case == "through" else 4)
            assert call.count(",") == max(0, words - 1), call
            assert ("()" in call) == (words == 0), call
            if words == 7:
                assert all(value in call for value in ("0xA4", "0xA5", "0xA6")), call


def check_joined_stack_words(neverd, folder):
    # Both arms set the ninth integer operand of the same BL in the
    # caller's outgoing area. A second, common argument follows the join.
    base, start, entry, target, frame = 0x460000, 0x2600, 0x400, 0x600, 0x2000
    other, ro = 0x780, 0x1200
    rejected = ("pointer", "partial", "narrow", "missing", "alias", "partial-alias", "clobber",
                "mutable", "opaque")
    overlays = ("alias-low", "low-alias", "leaf-low")
    for case in ("word", "int", "upper", "lower", "early", "overwrite", *overlays, *rejected):
        name = "printk" if case in ("int", "pointer", "mutable") else "consume"
        narrow = case in ("int", "narrow", "pointer", "mutable")
        store = 0xB90003EB if narrow else 0xF90003EB
        callee = ([0xB94003E8, 0xF94007E9] if case in ("int", "mutable") else [0xA94027E8])
        callee.extend(0x8B000000 | reg << 16 for reg in range(1, 10))
        callee.append(RET)
        # SUB SP,SP,#32; STP FP,LR,[SP,#16]; ADD FP,SP,#16.
        words = [0xD10083FF, 0xA9017BFD, 0x910043FD]
        epilogue = [0xA9417BFD, 0x910083FF, RET]
        left = [0x5280080B, store]   # MOV W11,#64; STR W11/X11,[SP]
        right = [0x5280086B, store]  # MOV W11,#67; STR W11/X11,[SP]
        if case == "partial":
            right[-1] = 0xB90003EB
        if case == "missing":
            right.pop()
        if case in ("lower", "opaque", *overlays):
            # MOVZ X11,#0x1234/#0xcba9,LSL #32; a later W store only
            # replaces the low half of the word on either path.
            left[0], right[0] = 0xD2C2468B, 0xD2D9752B
        if case in ("alias-low", "low-alias"):
            # X12 points at the actual slot on just one edge.
            left.append(0x910003EC)   # MOV X12,SP
            right.append(0xAA0103EC)  # MOV X12,X1
        if case == "early":
            right.extend(epilogue)
        words.append(0xB4000000 | (len(left) + 2) << 5)  # CBZ X0,right
        words.extend(left)
        words.append(0x14000000 | (len(right) + 1))
        words.extend(right)
        if case in ("alias", "partial-alias"):
            words.append(0xF9000022)  # STR X2,[X1]
        if case in ("upper", "partial-alias"):
            words.append(0xB90007E2)  # STR W2,[SP,#4]
        if case in ("clobber", "overwrite", "opaque", "leaf-low"):
            words.append(branch(entry + 4 * len(words), other) | 1 << 31)
        if case in ("opaque", "leaf-low"):
            words.append(0x52800A22)  # MOV W2,#81
        if case == "alias-low":
            words.append(0xF9000183)  # STR X3,[X12]
        if case in ("lower", "opaque", *overlays):
            words.append(0xB90003E2)  # STR W2,[SP]
        if case == "low-alias":
            words.append(0xF9000183)
        if case == "overwrite":
            words.extend((0x5280090B, 0xF90003EB))  # overwrite with 72
        words.extend((0x528009AB, 0xF90007EB))  # MOV W11,#77; STR X11,[SP,#8]
        words.extend(0x52800000 | reg << 5 | reg for reg in range(1, 8))
        words.append(0x10000000 | (ro - entry - 4 * len(words)) << 3
                     if name == "printk" else 0x52800120)
        words.append(branch(entry + len(words) * 4, target) | 1 << 31)
        words.extend(epilogue)
        # The empty leaf preserves caller storage. A direct callee writing
        # its incoming SP changes the hidden high half, not its C arguments.
        helper = [0xD2D97529, 0xF90003E9, RET] if case == "opaque" else [RET]
        frames = kernel_frame_table(
            frame, [(entry, len(words) * 4), (target, len(callee) * 4),
                    (other, len(helper) * 4)])
        labels = [(entry, "Tforward"), (target, "T" + name), (other, "Tintervene"),
                  (frame, "R__eh_frame_start"), (frame + len(frames), "R__eh_frame_end"),
                  (ro, "R__start_rodata"), (ro + 0x80, "R__end_rodata")]
        if case == "mutable":
            labels.extend(((ro, "D__start_ro_after_init"), (ro + 32, "D__end_ro_after_init")))
        data = make_image(start, extra_symbols=labels)
        struct.pack_into("<Q", data, 16, 0x4000)
        data[frame:frame + len(frames)] = frames
        struct.pack_into(f"<{len(words)}I", data, entry, *words)
        struct.pack_into(f"<{len(callee)}I", data, target, *callee)
        struct.pack_into(f"<{len(helper)}I", data, other, *helper)
        fmt = b"%c" * 7 + (b"%p" if case == "pointer" else b"%c") + b"%llx"
        data[ro:ro+len(fmt)] = fmt
        path = folder / ("join-" + case + ".Image")
        path.write_bytes(data)
        opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
        for source in kernel_sources(neverd, opts, base + entry, folder / "join.c"):
            assert name + "(" in source and "0x4D" in source, (case, source)
            if case in rejected:
                assert "__builtin_trap" in source, (case, source)
                continue
            assert "__builtin_trap" not in source, (case, source)
            if case == "early":
                assert "0x40" in source and "0x43" not in source, source
            elif case == "overwrite":
                assert "0x48" in source and "0x43" not in source, source
            elif case in overlays:
                # Not just two stores in dead storage: the actual operand
                # must re-read that word or preserve its high-half choice.
                call = next(line for line in source.splitlines()
                            if line.startswith(" ") and "consume(" in line)
                ninth = call.rsplit(",", 2)[1].strip()
                if "stack_storage." in ninth or re.fullmatch(r"ld[\d_]+", ninth):
                    continue
                if "0x123400000051" in ninth and "0xCBA900000051" in ninth:
                    assert case == "leaf-low", source
                    continue
                # An unaliased leaf can either keep the full local with a
                # low-word store, or select only its high word after SROA.
                assert case == "leaf-low", source
                high = re.search(r"\b(\w+) = 0xCBA9(00000000)?;", source)
                assert high, source
                local, zeros = high.groups()
                assert f"{local} = 0x1234{zeros or ''};" in source, source
                if zeros:
                    assert ninth == local and f"*(uint32_t *)&{local} = 0x51;" in source, source
                else:
                    assert local in ninth and "<< 0x20" in ninth and "| 0x51" in ninth, source
            elif case == "lower":
                assert "0x1234" in source and "0xCBA9" in source, source
            else:
                assert "0x40" in source and "0x43" in source, source
                if case == "upper":
                    assert "<< 0x20" in source, source


def check_selected_log_formats(neverd, folder):
    """Only known immutable alternatives can bound the variadic suffix."""
    start, base, fn, log, ro = 0x1000, 0xFFFFFFC004000000, 0xB00, 0xE00, 0x2000
    path = folder / "log-select.elf"
    for name, case in (("printk", "equal"), ("_dev_warn", "equal"),
                       ("_dev_err", "wider"), ("_dev_info", "mutable"),
                       ("_dev_err", "dynamic")):
        data, blob = make_image(start), bytearray(256)
        blob[:6] = b"first\0"
        extra = b"next %d\0" if case == "wider" else b"next\0"
        offset = 192 if case == "mutable" else 32
        blob[offset:offset + len(extra)] = extra
        slot = int(name != "printk")
        words = (
            PUSH_LR, 0x10000008 | (ro - fn - 4) << 3,  # adr x8,first
            0xAA0103E9 if case == "dynamic" else 0x10000009 | (ro + offset - fn - 8) << 3,
            0xF100001F, 0x9A890100 | slot,  # cmp x0,#0; csel xN,x8,x9,eq
            # Compute the device as a word. Only the external prototype
            # now names its record; the caller's parameters cannot supply it.
            0x91004000 if slot else NOP,  # add x0,x0,#16
            0x528001A1 + slot, branch(fn + 28, log) | 1 << 31,  # extra Wn = 13
            0x528000E0, POP_LR, RET)
        struct.pack_into(f"<{len(words)}I", data, fn, *words)
        struct.pack_into("<I", data, log, RET)
        labels = [("log_it", 0x12, 1, fn, len(words) * 4), (name, 0x12, 1, log, 4),
                  ("__start_rodata", 0x10, 5, ro, 0), ("__end_rodata", 0x10, 5, ro + 256, 0),
                  ("__start_ro_after_init", 0x10, 5, ro + 192, 0),
                  ("__end_ro_after_init", 0x10, 5, ro + 224, 0)]
        path.write_bytes(linked_elf(data, start, base, rodata=blob, extra_symbols=labels))
        for src in kernel_sources(neverd, [str(path)], base + fn, folder / "log-select.c"):
            assert "__builtin_trap" not in src, (case, src)
            if slot:
                assert f"void {name}(device*, " in src, src
                assert "typedef struct device device;" in src, src
            calls = re.findall(rf"^ +(?:.*?\b)?{name}\((.*)\);", src, re.MULTILINE)
            assert len(calls) == 1 and calls[0].count(",") == slot + (case != "equal"), (case, src)


def check_joined_log_formats(neverd, folder):
    # Several diagnostics share one printk. The log prefix consumes W1;
    # merely setting W2 at the join does not make it a format argument.
    start, base, fn, ro = 0x1000, 0xFFFFFFC004000000, 0xC00, 0x2000
    log, entry, arms = 0xE00, fn + 4, 7
    first = entry + 4 * (arms - 1)
    join = first + 8 * arms
    labels = [("log_error", 0x12, 1, fn, join + 20 - fn), ("printk", 0x12, 1, log, 4),
              ("__start_rodata", 0x10, 5, ro, 0), ("__end_rodata", 0x10, 5, ro + 256, 0),
              ("__start_ro_after_init", 0x10, 5, ro + 192, 0),
              ("__end_ro_after_init", 0x10, 5, ro + 224, 0)]
    path = folder / "log-join.elf"
    for case in ("constant", "wider", "mutable"):
        blob, data = bytearray(256), make_image(start)
        struct.pack_into("<I", data, fn, PUSH_LR)
        for i in range(arms):
            arm = first + i * 8
            if i:
                at = entry + 4 * (i - 1)
                # tbz w0,#i,arm
                struct.pack_into("<I", data, at, 0x36000000 | i << 19 | (arm - at) << 3)
            offset = 192 if i == 2 and case == "mutable" else 16 * i
            text = f"\x013[{i}] %d".encode() + (b" %d" if i == 4 and case == "wider" else b"")
            blob[offset:offset + len(text)] = text
            struct.pack_into("<II", data, arm, 0x10000000 | (ro + offset - arm) << 3,
                             branch(arm + 4, join))
        struct.pack_into("<5I", data, join, 0x52800121, 0x528001A2,
                         branch(join + 8, log) | 1 << 31, POP_LR, RET)
        struct.pack_into("<I", data, log, RET)
        path.write_bytes(linked_elf(data, start, base, rodata=blob, extra_symbols=labels))
        for src in kernel_sources(neverd, [str(path)], base + fn, folder / "log-join.c"):
            calls = re.findall(r"^ +(?:.*?\b)?printk\((.*)\);", src, re.MULTILINE)
            assert len(calls) == 1 and "__builtin_trap" not in src, src
            assert calls[0].count(",") == (1 if case == "constant" else 2), (case, src)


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


def check_rcu_quiescent_state(neverd, folder):
    # The TREE_RCU helper takes no arguments. A clobbered x0 following a
    # context switch is not an input to the call or a return from rcu_qs.
    start = 0x1000
    caller, helper = start + 0xC0, start + 0xE0
    path, output = folder / "quiescent.Image", folder / "quiescent.c"
    opts = [str(path), "--loader=binary", "--processor=aarch64"]
    for version in ("4.19.0", "4.20.0"):
        data = make_image(start, contexts=True, version=version,
                          extra_symbols=[(caller, "Treport_state"), (helper, "trcu_qs")])
        struct.pack_into("<7I", data, caller, BTI, PUSH_LR, 0x52800060,
                         branch(caller + 12, helper) | 1 << 31, 0x52800000, POP_LR, RET)
        struct.pack_into("<3I", data, helper, BTI, 0x52800020, RET)
        path.write_bytes(data)
        for text in kernel_sources(neverd, opts, helper, output):
            if version == "4.19.0":
                assert re.search(r"(?m)^(?:u?int(?:32|64)_t) \w+\((?:void)?\) \{", text), text
            else:
                assert re.search(r"(?m)^void rcu_qs\((?:void)?\) \{", text), text
        if version == "4.20.0":
            for text in kernel_sources(neverd, opts, caller, output):
                assert re.search(r"(?m)^\s+rcu_qs\(\);", text), text
                assert "__builtin_trap" not in text, text


def check_rcu_cleanup(neverd, folder):
    # One early exit preserves an unread X0 while the other path calls a
    # helper. Do not turn the join into a forwarded argument and result.
    start, caller, cleanup, work = 0x1800, 0x740, 0x780, 0x7C0
    output = folder / "cleanup.c"
    for helper, elf in (("rcu_cleanup_after_idle", False), ("rcu_cleanup_after_idle", True),
                        ("invoke_rcu_core", False), ("rcu_softirq_qs", False),
                        ("rcu_softirq_qs", True), ("rcu_eqs_enter", False),
                        ("rcu_eqs_exit", True)):
        symbols = [("rcu_nmi_enter", 0x12, 1, caller, 24),
                   (helper, 0x02, 1, cleanup, 32), ("advance", 0x02, 1, work, 12)]
        labels = [(at, ("T" if info == 0x12 else "t") + name)
                  for name, info, _, at, _ in symbols]
        base = 0x320000 if elf else 0
        path = folder / ("cleanup.elf" if elf else "cleanup.Image")
        opts = [str(path)] if elf else [str(path), "--loader=binary", "--processor=aarch64"]
        for reads in (False, True):
            data = make_image(start, contexts=True, extra_symbols=labels,
                              symbol_prefixes=("trcu_cleanup_", "tinvoke_rcu_", "trcu_softirq_",
                                               "trcu_eqs_"))
            struct.pack_into("<6I", data, caller, BTI, PUSH_LR, 0x528000E0 if reads else NOP,
                             branch(caller + 12, cleanup) | 1 << 31, POP_LR, RET)
            # MRS X8,TPIDR_EL1; CBZ X8/X0,out; MOV X0,X8; BL advance
            struct.pack_into("<8I", data, cleanup, BTI, PUSH_LR, 0xD538D088,
                             0xB4000060 if reads else 0xB4000068, 0xAA0803E0,
                             branch(cleanup + 20, work) | 1 << 31, POP_LR, RET)
            struct.pack_into("<3I", data, work, BTI, 0x91000400, RET)
            path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=symbols)
                             if elf else data)
            for text in kernel_sources(neverd, opts, base + caller, output):
                assert re.search(r"(?m)^void rcu_nmi_enter\((?:void)?\) \{", text), text
                assert "__builtin_trap" not in text, text
                args = r"(?:\(u?int64_t\))?7" if reads else ""
                assert re.search(rf"(?m)^ +{helper}\({args}\);", text), text
            for text in kernel_sources(neverd, opts, base + cleanup, output):
                if reads:
                    assert re.search(rf"{helper}\(u?int64_t arg0\) \{{", text), text
                else:
                    assert re.search(rf"(?m)^void {helper}\((?:void)?\) \{{", text), text
                assert "tpidr_el1" in text and "__builtin_trap" not in text, text


def check_rcu_chain(neverd, folder):
    # Both outlined helpers may leave X0 intact. An empty signature for
    # the first does not mean it kills a live argument of the second.
    idle, exit_eqs, tick, cleanup, advance = 0x740, 0x780, 0x7C0, 0x800, 0x840
    for reads in (False, True):
        bodies = [
            (idle, "rcu_idle_exit",
             (BTI, PUSH_LR, 0x528000E0 if reads else NOP,  # mov w0,#7
              branch(idle + 12, exit_eqs) | 1 << 31, POP_LR, RET)),
            (exit_eqs, "rcu_eqs_exit",
             (BTI, PUSH_LR, 0xD538D088, 0xB4000068,  # mrs x8,tpidr_el1; cbz x8,out
              branch(exit_eqs + 16, tick) | 1 << 31,
              branch(exit_eqs + 20, cleanup) | 1 << 31, POP_LR, RET)),
            (tick, "rcu_dynticks_eqs_exit", (BTI, RET)),
            (cleanup, "rcu_cleanup_after_idle",
             (BTI, PUSH_LR, 0xD538D088, 0xB4000060 if reads else 0xB4000068,
              0xAA0803E0, branch(cleanup + 20, advance) | 1 << 31, POP_LR, RET)),
            (advance, "advance", (BTI, 0x91000400, RET)),
        ]
        for opts, base in kernel_body_pairs(folder, f"rcu-chain-{reads}", bodies):
            for text in kernel_sources(neverd, opts, base + idle, folder / "rcu-chain.c"):
                assert re.search(r"(?m)^void rcu_idle_exit\((?:void)?\) \{", text), text
                args = r"(?:\(u?int64_t\))?7" if reads else ""
                assert re.search(rf"(?m)^ +rcu_eqs_exit\({args}\);", text), text
                assert "__builtin_trap" not in text, text


def check_idle_clock(neverd, folder):
    # A retry around an indirect clock read must not make the caller pass
    # either its incoming X0 or the first timestamp across a void idle exit.
    start, entry, leave, clock = 0x1800, 0x600, 0x680, 0x700
    for name in ("sched_clock", "sched_clock_noinstr", "sched_clock_cpu"):
        for elf in (False, True):
            base = 0x850000 if elf else 0
            cpu = name == "sched_clock_cpu"
            # Save X19/X20. Snapshot sequence in W20, BLR read_clock,
            # retry on change. Only the CPU-specific function takes W0.
            reader = [BTI, PUSH_LR, 0xA9BF53F3, 0xD538D093, 0xB9400274, 0xF9400668,
                      0xD63F0100, 0xB9400268, 0x6B14011F, 0x54FFFF61, 0xA8C153F3, POP_LR, RET]
            # BL clock; CBZ X0, skip; BL ct_idle_exit; skip: BL clock; LSR X0,X0,#32.
            prefix = [branch(entry + 8, clock) | 1 << 31, 0xB4000040, branch(entry + 16, leave) | 1 << 31]
            code = [
                (entry, "read_clock", [BTI, PUSH_LR, *([NOP, NOP, 0x52800120] if cpu else prefix),
                                       branch(entry + 20, clock) | 1 << 31, 0xD360FC00, POP_LR, RET]),
                (leave, "ct_idle_exit", [BTI, 0xD538D088, 0xF900011F, RET]),
                (clock, name, [BTI, 0xD3407C00, RET] if cpu else reader),
            ]
            labels = [(at, "T" + n) for at, n, _ in code]
            syms = [(n, 0x12, 1, at, 4 * len(words)) for at, n, words in code]
            data = make_image(start, contexts=True, extra_symbols=labels,
                              version="5.10.0" if name == "sched_clock" else "6.6.0",
                              symbol_prefixes=("Tsched_clock", "Tct_idle_"))
            for at, _, words in code:
                struct.pack_into(f"<{len(words)}I", data, at, *words)
            path = folder / ("clock.elf" if elf else "clock.Image")
            path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=syms)
                             if elf else data)
            opts = [str(path)] if elf else [str(path), "--loader=binary", "--processor=aarch64"]
            for text in kernel_sources(neverd, opts, base + entry, folder / "clock.c"):
                body = text.split(" {", 1)[1]
                if cpu:
                    assert re.search(r"(?:sched_clock_cpu|sub_700)\((?:\(u?int64_t\))?9\)", body), text
                else:
                    assert body.count(f"{name}()") == 2 and "arg0" not in body, text
                    assert "ct_idle_exit();" in body, text
                    assert re.search(rf"(?m)^(?:extern )?uint64_t {name}\((?:void)?\);", text), text
                assert "__builtin_trap" not in text, text


def check_context_transitions(neverd, folder):
    # The static transition has two source parameters. With all callers
    # specialized, neither X0 nor X1 is live; a fast exit can preserve both.
    # The inner state change still takes a real W0, not the caller's X1.
    start, entry, transition, state = 0x1800, 0x600, 0x680, 0x700
    output = folder / "tracking.c"
    offset = 0x780
    for case in ("specialized", "read-x0", "read-x1", "unknown", "outlined", "wrong-register"):
        for elf in (False, True):
            direction = "enter" if elf else "exit"
            caller = "ct_idle_exit" if elf else "ct_idle_enter"
            helper = "ct_kernel_" + direction
            change = helper + "_state" if case != "unknown" else "other_state"
            value = 3 if elf else 5
            valid = case in ("specialized", "outlined")
            outlined = case in ("outlined", "wrong-register")
            base = 0x850000 if elf else 0
            guard = 0 if outlined else {"read-x0": 0, "read-x1": 1}.get(case, 8)
            read = branch(transition + 8, offset) | 1 << 31 if outlined else 0xD538D088
            code = [
                (entry, caller, 0x12, [BTI, PUSH_LR, NOP if valid else 0x528000E0,
                                      NOP if valid else 0x52800101,
                                      branch(entry + 16, transition) | 1 << 31, POP_LR, RET]),
                # MRS X8,TPIDR_EL1 or BL offset; CBZ Xn, out; MOV W0,#value; BL change.
                (transition, helper, 0x02, [BTI, PUSH_LR, read, 0xB4000060 | guard,
                                            0x52800000 | value << 5,
                                            branch(transition + 20, state) | 1 << 31, POP_LR, RET]),
                (state, change, 0x02, [BTI, 0xD538D088, 0xB9000101 if case == "unknown"
                                       else 0xB9000100, RET]),
            ]
            if outlined:
                code.append((offset, "offset_leaf", 0x02, [0xD538D080 if valid else 0xD538D081, RET]))
            labels = [(at, ("T" if info == 0x12 else "t") + name) for at, name, info, _ in code]
            syms = [(name, info, 1, at, 4 * len(words)) for at, name, info, words in code]
            data = make_image(start, contexts=True, extra_symbols=labels, version="6.1.0",
                              symbol_prefixes=("Tct_idle_", "tct_kernel_"))
            for at, _, _, words in code:
                struct.pack_into(f"<{len(words)}I", data, at, *words)
            # Both the outlined read and its inlined equivalent can switch
            # to TPIDR_EL2. Writing X1 instead leaves the tested X0 live.
            site = offset if outlined else transition + 8
            reg = 0 if case == "outlined" else 1 if outlined else 8
            table, replacement = start + CONTEXT_TABLE_OFFSET, start + REPLACEMENT_OFFSET
            struct.pack_into("<I", data, replacement, 0xD53CD040 | reg)
            struct.pack_into("<iiHBB", data, table, site - table, replacement - table - 4,
                             27, 4, 4)
            path = folder / ("tracking.elf" if elf else "tracking.Image")
            path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=syms)
                             if elf else data)
            opts = [str(path)] if elf else [str(path), "--loader=binary", "--processor=aarch64"]
            if valid:
                for text in kernel_sources(neverd, opts, base + entry, output):
                    assert f"{helper}();" in text and "arg0" not in text, text
                    assert re.search(rf"(?m)^(?:extern )?void {helper}\((?:void)?\);", text), text
                    assert "__builtin_trap" not in text, text
            for text in kernel_sources(neverd, opts, base + transition, output):
                if valid:
                    assert re.search(rf"(?m)^void {helper}\((?:void)?\) \{{", text), text
                    assert f"void {change}(int32_t);" in text, text
                    assert (f"{change}({value});" in text or
                            f"{change}((int32_t)({value}));" in text), text
                else:
                    assert re.search(rf"{helper}\([^)]*arg\d", text), (case, text)
                assert "__builtin_trap" not in text, text


def check_rcu_kthread(neverd, folder):
    # invoke_rcu_core may call an out-of-line worker without setting X0.
    # An unrecognized worker or a read after the call keeps the input live.
    start, caller, worker, irq = 0x1800, 0x400, 0x480, 0x500
    path, output = folder / "worker.Image", folder / "worker.c"
    opts = [str(path), "--loader=binary", "--processor=aarch64"]
    for known, read_after in ((True, False), (False, False), (True, True)):
        name = "invoke_rcu_core_kthread" if known else "invoke_rcu_core_other"
        labels = [(caller, "tinvoke_rcu_core"), (worker, "t" + name)]
        data = make_image(start, contexts=True, extra_symbols=labels,
                          symbol_prefixes=("tinvoke_rcu_core",))
        # No work; raise_softirq(9); or invoke_rcu_core_kthread().
        struct.pack_into("<12I", data, caller, BTI, PUSH_LR, 0xD538D088, 0xB40000E8,
                         0x36000088, 0x52800120, branch(caller + 24, irq) | 1 << 31,
                         branch(caller + 28, caller + 40), branch(caller + 32, worker) | 1 << 31,
                         0xF9000100 if read_after else NOP, POP_LR, RET)
        struct.pack_into("<4I", data, worker, BTI, 0xD538D089,
                         0xF900013F if known else 0xF9000120, RET)
        struct.pack_into("<3I", data, irq, BTI, 0x91000400, RET)
        path.write_bytes(data)
        for text in kernel_sources(neverd, opts, caller, output):
            if known and not read_after:
                assert re.search(r"(?m)^void invoke_rcu_core\((?:void)?\) \{", text), text
                assert "invoke_rcu_core_kthread();" in text, text
            else:
                assert re.search(r"invoke_rcu_core\(u?int64_t arg0\) \{", text), text
            assert "__builtin_trap" not in text, text


def check_printk_context(neverd, folder):
    # Per-CPU printk context updates have no scalar ABI. A caller can
    # still have unrelated live values in X0 around omitted helpers.
    start, caller, first, last, after, consume = 0x1800, 0x400, 0x480, 0x4C0, 0x500, 0x520
    path, output = folder / "context.Image", folder / "context.c"
    opts = [str(path), "--loader=binary", "--processor=aarch64"]
    for prefix in ("printk_nmi_", "printk_nmi_direct_", "__printk_safe_"):
        enter, leave = prefix + "enter", prefix + "exit"
        labels = [(caller, "Tnotify"), (first, "T" + enter), (last, "T" + leave),
                  (after, "Tpreempt_schedule_notrace"), (consume, "Tprintk_nmi_enter_event")]
        data = make_image(start, contexts=True, extra_symbols=labels,
                          symbol_prefixes=("Tprintk_nmi_",))
        struct.pack_into("<10I", data, caller, BTI, PUSH_LR, 0xF900001F,
                         branch(caller + 12, first) | 1 << 31, 0x52800060,
                         branch(caller + 20, last) | 1 << 31, 0x528000E0,
                         branch(caller + 28, consume) | 1 << 31, POP_LR, RET)
        for at in (first, last):
            # MRS X9,TPIDR_EL1; LDXR/ADD/STXR; retry; CBZ skips scheduling.
            struct.pack_into("<11I", data, at, BTI, PUSH_LR, 0xD538D089,
                             0x885F7D28, 0x11000508, 0x880B7D28, 0x35FFFFAB, 0x34000048,
                             branch(at + 32, after) | 1 << 31, POP_LR, RET)
        struct.pack_into("<I", data, after, RET)
        struct.pack_into("<2I", data, consume, 0x91000400, RET)
        path.write_bytes(data)
        for text in kernel_sources(neverd, opts, caller, output):
            for name in (enter, leave):
                assert f"void {name}(void);" in text and f"    {name}();" in text, text
            # A similar spelling is not the same operation: keep the real 7.
            assert re.search(r"(?m)^ +return .*\((?:\(u?int64_t\))?7\);", text), text
            assert "__builtin_trap" not in text, text


def check_ftrace_dump(neverd, folder):
    # ftrace_dump_mode is a four-byte unsigned enum on both tested kernel branches.
    # Preserve the store and caller's later W0 result, not the helper's
    # transient W0. A neighbouring name is not this kernel contract.
    start, caller, dump, other = 0x1800, 0x400, 0x480, 0x500
    symbols = [("trace_caller", 0x12, 1, caller, 28),
               ("ftrace_dump", 0x12, 1, dump, 24),
               ("ftrace_dump_count", 0x12, 1, other, 12)]
    for elf in (False, True):
        base = 0x420000 if elf else 0
        data = make_image(start, contexts=True, version="6.18.0" if elf else "5.10.0",
                          extra_symbols=[(at, "T" + name) for name, _, _, at, _ in symbols],
                          symbol_prefixes=("Tftrace_dump",))
        struct.pack_into("<7I", data, caller, BTI, PUSH_LR, 0x52800040,
                         branch(caller + 12, dump) | 1 << 31, 0x52800160, POP_LR, RET)
        # CBZ W0,out; MRS X8,TPIDR_EL1; STR W0,[X8]; MOV W0,#17.
        struct.pack_into("<6I", data, dump, BTI, 0x34000080, 0xD538D088,
                         0xB9000100, 0x52800220, RET)
        struct.pack_into("<3I", data, other, BTI, add_w0(1), RET)
        path = folder / ("trace.elf" if elf else "trace.Image")
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=symbols)
                         if elf else data)
        opts = [str(path)] if elf else [str(path), "--loader=binary", "--processor=aarch64"]
        output = folder / "trace.c"
        for text in kernel_sources(neverd, opts, base + dump, output):
            assert "void ftrace_dump(uint32_t oops_dump_mode) {" in text, text
            assert re.search(r"(?m)^ +\*\(uint32_t *\*\).* = oops_dump_mode;", text), text
            assert "tpidr_el1" in text and "__builtin_trap" not in text, text
        for text in kernel_sources(neverd, opts, base + caller, output):
            assert re.search(r"(?m)^ +ftrace_dump\((?:2|\(uint32_t\)\(2\))\);", text), text
            assert "return 0xB;" in text and "__builtin_trap" not in text, text
        for text in kernel_sources(neverd, opts, base + other, output):
            assert re.search(r"(?m)^ +return .*arg0 \+ 1", text), text


def check_void_forwarders(neverd, folder):
    # A no-argument wrapper does not carry a phantom x0 to its own helper.
    # Keep the fpsimd_save_state family (which takes a buffer) distinct.
    start, caller, helper = 0x1800, 0x740, 0x780
    path, output = folder / "forward.Image", folder / "forward.c"
    opts = [str(path), "--loader=binary", "--processor=aarch64"]
    for outer, inner in (("rcu_irq_enter", "rcu_nmi_enter"),
                         ("rcu_irq_exit", "rcu_nmi_exit"),
                         ("preempt_schedule", "preempt_schedule_common"),
                         ("cpu_hyp_reinit", "cpu_hyp_init_context"),
                         ("task_work_run", "disable_trace_on_warning"),
                         ("synchronize_rcu", "synchronize_rcu_expedited"),
                         ("fpsimd_save_and_flush_cpu_state", "fpsimd_save")):
        # The first compressed token can extend beyond a shared prefix.
        data = make_image(start, symbol_prefixes=("Tsynchronize_", "tsynchronize_rcu_"),
                          extra_symbols=[(caller, "T" + outer),
                                                (helper, "t" + inner),
                                                (helper + 16, "tafter_helper")])
        struct.pack_into("<5I", data, caller, BTI, PUSH_LR,
                         branch(caller + 8, helper) | 1 << 31, POP_LR, RET)
        # MRS X8,TPIDR_EL1; STR WZR,[X8]
        struct.pack_into("<4I", data, helper, BTI, 0xD538D088, 0xB900011F, RET)
        path.write_bytes(data)
        for text in kernel_sources(neverd, opts, caller, output):
            assert re.search(rf"(?m)^void {outer}\((?:void)?\) \{{", text), text
            assert re.search(rf"(?m)^\s+{inner}\(\);", text), text
            assert "__builtin_trap" not in text and "arg0" not in text, text


def check_boot_call_arity(neverd, folder):
    # Unrelated writes to X1 before a one-argument void call are not
    # additional parameters. The return register is redefined afterwards.
    start, caller, helper = 0x1800, 0x740, 0x780
    path, output = folder / "early.Image", folder / "early.c"
    data = make_image(start, version="6.6.0", symbol_prefixes=("Trandom_init_",), extra_symbols=[
        (caller, "Tsetup"), (helper, "Trandom_init_early"), (helper + 4, "tafter_early")])
    struct.pack_into("<7I", data, caller, BTI, PUSH_LR, 0x528009A1,
                     branch(caller + 12, helper) | 1 << 31, 0x528002A0, POP_LR, RET)
    struct.pack_into("<I", data, helper, RET)
    path.write_bytes(data)
    opts = [str(path), "--loader=binary", "--processor=aarch64"]
    for text in kernel_sources(neverd, opts, caller, output):
        assert re.search(r"(?m)^\s+random_init_early\([^,\n]*arg0[^,\n]*\);", text), text
        assert "void random_init_early(" in text and "__builtin_trap" not in text, text


def check_hyp_init_calls(neverd, folder):
    # A discarded int result does not supply X0 to the next zero-argument
    # helper on either arm of the feature test. The predicate and subsequent
    # status, unlike that first result, are actually used.
    start, caller, high = 0x2000, 0x400, 0x480
    trace, auth, logical, psci, sve, wide = range(0x500, 0x5c0, 0x20)
    helpers = [(trace, "hyp_trace_init_events"), (auth, "pkvm_hyp_init_ptrauth"),
               (logical, "init_cpu_logical_map"), (psci, "init_psci_relay"),
               (sve, "init_pkvm_host_sve_state"), (wide, "get_random_u64")]
    symbols = [("init_hyp_mode", 0x12, 1, caller, 56), ("high_word", 0x12, 1, high, 28)]
    symbols += [(name, 0x12, 1, pc, 8) for pc, name in helpers]

    def call(pc, dest):
        return branch(pc, dest) | 1 << 31

    for elf in (False, True):
        base = 0x520000 if elf else 0
        data = make_image(start, version="6.12.0", contexts=True,
                          extra_symbols=[(pc, "T" + name) for name, _, _, pc, _ in symbols],
                          symbol_prefixes=("Tinit_", "Tpkvm_hyp_", "Thyp_trace_"))
        # MRS X8,TPIDR_EL1; TBZ W8,#0,logical; ... TBZ W0,#0,fail.
        struct.pack_into("<14I", data, caller, BTI, PUSH_LR, call(caller + 8, trace),
                         0xD538D088, 0x36000048, call(caller + 20, auth),
                         call(caller + 24, logical), call(caller + 28, psci),
                         0x36000060, call(caller + 36, sve), branch(caller + 40, caller + 48),
                         0x528002E0, POP_LR, RET)
        struct.pack_into("<7I", data, high, BTI, PUSH_LR, call(high + 8, trace),
                         call(high + 12, wide), 0xD360FC00, POP_LR, RET)  # LSR X0,X0,#32
        for pc, _ in helpers:
            struct.pack_into("<2I", data, pc, 0xD2C00020 if pc == wide else 0x52800020, RET)
        path = folder / ("hyp-init.elf" if elf else "hyp-init.Image")
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=symbols)
                         if elf else data)
        opts = [str(path)] if elf else [str(path), "--loader=binary", "--processor=aarch64"]
        output = folder / "hyp-init.c"
        for text in kernel_sources(neverd, opts, base + caller, output):
            assert "__builtin_trap" not in text and "arg0" not in text, text
            # Both f() and f(void) define a function with no parameters.
            assert re.search(r"int32_t init_hyp_mode\((?:void)?\)\s*\{", text), text
            for _, name in helpers[:-1]:
                assert f"{name}()" in text, text
            assert "0x17" in text and "if (" in text, text
        for text in kernel_sources(neverd, opts, base + high, output):
            assert "get_random_u64()" in text and "__builtin_trap" not in text, text
            assert re.search(r">> (?:32|0x20)\b", text), text


def check_hyp_va_width(neverd, folder):
    # Hold the release constant. A backport can switch the VA-width
    # parameter in either direction. A wide read proves neither signature.
    start, caller, target = 0x1800, 0x700, 0x780
    name = "kvm_hyp_init_protection"
    for case, save, use in (("input", 0x2A0003E8, 0x0B080000),   # W8=W0; W0+=W8
                            ("none", NOP, NOP),
                            ("wide", 0xAA0003E8, 0x8B080000)):  # X8=X0; X0+=X8
        data = make_image(start, version="6.12.0", extra_symbols=[
            (caller, "Tsetup"), (target, "T" + name), (target + 20, "tafter_protect")])
        struct.pack_into("<7I", data, caller, BTI, PUSH_LR, 0x52800540,
                         branch(caller + 12, target) | 1 << 31, add_w0(3), POP_LR, RET)
        struct.pack_into("<5I", data, target, BTI, save, 0x52800020, use, RET)
        path, output = folder / "protect.Image", folder / "protect.c"
        path.write_bytes(data)
        opts = [str(path), "--loader=binary", "--processor=aarch64"]
        for text in kernel_sources(neverd, opts, caller, output):
            assert "__builtin_trap" not in text, text
            if case == "wide":
                assert f"int32_t {name}(uint32_t" not in text, text
                assert f"int32_t {name}(void)" not in text, text
            elif case == "input":
                assert f"int32_t {name}(uint32_t" in text, text
                assert re.search(rf"\b{name}\([^;\n]*\b0x2A\b", text), text
            else:
                assert f"int32_t {name}(void)" in text and f"{name}()" in text, text


def check_allocation_forwarders(neverd, folder):
    # preferred_nid may disappear on non-NUMA builds, but the nodemask
    # still travels in x3. A genuine w2 setup must not disappear with it.
    start, wrapper, allocate, zone, probe = 0x1800, 0x400, 0x500, 0x600, 0x680
    for elf, name, helper, case in (
            (False, "__alloc_pages_nodemask", "current_alloc_flags", "unused"),
            (True, "__alloc_pages", "static_key_count", "unused"),
            (False, "__alloc_pages_noprof", "static_key_count", "supplied"),
            (False, "__alloc_pages_nodemask", "static_key_count", "late-read"),
            (True, "__alloc_pages", "static_key_count_other", "unknown"),
            (False, "__alloc_pages", "current_alloc_flags", "wrong-release")):
        base = 0x940000 if elf else 0x340000
        suffix = "_noprof" if name.endswith("_noprof") else ""
        free = "get_free_pages_noprof" if suffix else "__get_free_pages"
        zeroed = "get_zeroed_page" + suffix
        page = wrapper - 0x40
        refill = 0x700
        bodies = {
            page: (zeroed, [
                BTI, PUSH_LR, 0x32180000, 0x52800001,  # orr w0,w0,#0x100; mov w1,#0
                branch(page + 16, wrapper) | 1 << 31, POP_LR, RET]),
            wrapper: (free, [
                BTI, PUSH_LR, 0x121E7800, 0xD2800E63,  # and w0,w0,#-3; mov x3,#115
                0x528002E2 if case == "supplied" else NOP,  # mov w2,#23
                branch(wrapper + 20, allocate) | 1 << 31, POP_LR, RET]),
            allocate: (name, [
                BTI, PUSH_LR, 0x0B010000, 0x8B030000,  # read w0, w1 and x3
                branch(allocate + 16, zone) | 1 << 31,
                branch(allocate + 20, probe) | 1 << 31,
                0x8B020000 if case == "late-read" else NOP,  # add x0,x0,x2
                0xAA1F03E2, POP_LR, RET]),
            zone: ("gfp_zone", [BTI, 0x12000400, RET]),
            probe: (helper, [BTI, 0x12000400, RET]),
            refill: ("__page_frag_cache_refill", [
                BTI, PUSH_LR, 0xA9BF53F3, 0xAA0003F3,  # save x19,x20; x19=nc
                0x2A0103F4, 0x2A0103E0, 0x52800061, 0xAA1F03E3,  # flags,3,?,NULL
                branch(refill + 32, allocate) | 1 << 31, 0xB50000A0,  # cbnz x0,store
                0x2A1403E0, 0x52800001, 0xAA1F03E3,  # flags,0,?,NULL
                branch(refill + 52, allocate) | 1 << 31,
                0xF9000260, 0xA8C153F3, POP_LR, RET]),  # str x0,[x19]; restore
        }
        labels, symbols = [], []
        for at, (label, ops) in bodies.items():
            labels += [(at, "T" + label), (at + 4 * len(ops), "tend_" + label)]
            symbols.append((label, 0x12, 1, at, len(ops) * 4))
        version = "6.6.0" if case == "wrong-release" else "5.10.0"
        data = make_image(start, contexts=True, extra_symbols=labels, version=version)
        for at, (_, ops) in bodies.items():
            struct.pack_into(f"<{len(ops)}I", data, at, *ops)
        path = folder / ("allocator.elf" if elf else "allocator.Image")
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=symbols)
                         if elf else data)
        opts = [str(path)] if elf else [str(path), "--processor=aarch64", "--loader=binary",
                                         f"--load-base={base:#x}"]
        if case == "unused":
            for text in kernel_sources(neverd, opts, base + refill, folder / "refill.c"):
                assert "__builtin_trap" not in text and "arg2" not in text, text
                assert re.search(r"__page_frag_cache_refill\([^,]*\bnc, uint32_t gfp_mask\) \{", text), text
                calls = list(re.finditer(rf"(?m)^ +\w+ = {name}\(([^;\n]+)\);$", text))
                assert len(calls) == 2, text
                for call, order in zip(calls, (3, 0)):
                    # LLVMC can share one zero-extension across both attempts.
                    mask = call[1].split(",", 1)[0]
                    if mask != "gfp_mask" and re.fullmatch(r"\w+", mask):
                        writes = list(re.finditer(rf"(?m)^ +{mask} = ([^;\n]+);$", text))
                        assert len(writes) == 1 and writes[0].end() < call.start(), text
                        mask = writes[0][1]
                    assert mask in ("gfp_mask", "(int64_t)gfp_mask", "(uint64_t)gfp_mask",
                                    "(uint64_t)((uint32_t)(gfp_mask))"), text
                    operands = re.sub(r"\((?:u?int(?:32|64)_t)\)", "", call[1]).split(",")
                    assert len(operands) == 4 and int(operands[1].strip(), 0) == order, text
                    assert int(operands[2].strip(), 0) == 0, text
                    assert int(operands[3].strip(), 0) == 0, text
        for text in kernel_sources(neverd, opts, base + wrapper, folder / "allocator.c"):
            assert free + "(uint32_t gfp_mask, uint32_t order) {" in text, text
            line = next(s for s in text.splitlines() if name + "(" in s and "order" in s)
            if case in ("late-read", "unknown", "wrong-release"):
                # A fixed helper does not kill x2, and an unknown one can read it.
                assert re.search(r"\border\s*,[^,]*__builtin_trap\(\)", line), text
                continue
            assert "__builtin_trap" not in text and "arg2" not in text, text
            operands = re.sub(r"\((?:u?int(?:32|64)_t)\)", "", line).split(",")
            assert len(operands) == 4 and "gfp_mask" in operands[0], text
            assert operands[1].strip() == "order", text
            assert int(operands[2].strip(), 0) == (23 if case == "supplied" else 0), text
            assert int(operands[3].strip().split(")")[0], 0) == 115, text
        for text in kernel_sources(neverd, opts, base + page, folder / "zeroed.c"):
            assert zeroed + "(uint32_t gfp_mask) {" in text, text
            assert "__builtin_trap" not in text and "arg1" not in text, text
            assert re.search(rf"\b{free}\([^,;]*gfp_mask[^,;]*,\s*(?:\(uint32_t\))?\(?0\)", text), text


def check_exact_page_calls(neverd, folder):
    """Do not forward a stale X2, or truncate an unrelated three-word call."""
    caller = 0x400
    targets = (
        ("alloc_pages_exact", 2), ("alloc_pages_exact_noprof", 2),
        ("free_pages_exact", 2), ("pkvm_destroy_hyp_vm", 1),
        ("drm_atomic_private_obj_init", 4),
        ("pkvm_init_hyp_services", 0), ("kvm_arm_init_hyp_services", 0),
        ("alloc_pages_exact_other", 3),
    )
    code = [BTI, PUSH_LR]
    bodies = []
    for i, (name, count) in enumerate(targets):
        pc = 0x900 + 0x40 * i
        for reg in range(5):
            code.append(0xD2800000 | (0x80 + reg) << 5 | reg)
        code.append(branch(caller + len(code) * 4, pc) | 1 << 31)
        # An untyped sibling really uses X2: add x0,x0,x1; add x0,x0,x2.
        body = [BTI, 0x8B010000, 0x8B020000, RET] if count == 3 else [BTI, RET]
        bodies.append((pc, name, body))
    code.extend((0x528002A0, POP_LR, RET))
    bodies.insert(0, (caller, "page_calls", code))
    for opts, base in kernel_body_pairs(folder, "exact", bodies, version="6.12.0"):
        for text in kernel_sources(neverd, opts, base + caller, folder / "page-calls.c"):
            assert "__builtin_trap" not in text and "no recovered" not in text, text
            for (pc, name, _), (_, count) in zip(bodies[1:], targets, strict=True):
                call = re.search(rf"(?m)^ +.*\b(?:{name}|sub_{base + pc:X})\((.*)\);$", text)
                assert call, text
                args = call[1].split(",") if call[1] else []
                assert len(args) == count, text


def check_sparse_register_arguments(neverd, folder):
    # X2 reaches the call through a join with a clobber, X3 is missing
    # outright, and the final word still has to arrive in X4. The first BL
    # in the consumer precedes the local writes to both missing registers.
    caller, clobber, consumer, helper, barrier = 0x800, 0x980, 0xA00, 0xB00, 0xC00
    for case in ("unused", "supplied", "read", "forward", "indirect"):
        clear = [0xAA1F03E2, 0xAA1F03E3]  # mov x2,xzr; mov x3,xzr
        bodies = [
            (caller, "pass_window", [
                PUSH_LR, 0xF9400049, 0xB4000049,  # ldr x9,[x2]; cbz x9,setup
                branch(caller + 12, clobber) | 1 << 31,
                0xD28000A0, 0xD28000E1,  # setup: mov x0,#5; mov x1,#7
                0xD28002E2 if case == "supplied" else NOP,  # mov x2,#23
                0xD2800E64,  # mov x4,#115
                branch(caller + 32, consumer) | 1 << 31, POP_LR, RET]),
            (clobber, "overwrite_words", [*clear, RET]),
            (consumer, "consume_window", [
                PUSH_LR, 0x8B010000, 0x8B040000,  # consume x0, x1 and x4
                0xD63F0100 if case == "indirect" else branch(consumer + 12, helper) | 1 << 31,
                *([0x8B020000, 0x8B030000] if case == "read" else []),
                *clear, POP_LR, RET]),
            (helper, "forward_word", [
                PUSH_LR, branch(helper + 4, barrier) | 1 << 31,
                0x8B030000 if case == "forward" else NOP,  # read x3 after a void call
                POP_LR, RET]),
            (barrier, "__rcu_read_lock", [RET]),
        ]
        for opts, base in kernel_body_pairs(folder, "sparse-" + case, bodies):
            callee = rf"(?:consume_window|sub_{base + consumer:X})"
            for text in kernel_sources(neverd, opts, base + caller, folder / "sparse.c"):
                call = re.search(rf"(?mi)^ +[^;\n]*\b{callee}\(([^;\n]*)\);", text)
                assert call, text
                args = re.sub(r"\(u?int(?:32|64)_t\)", "", call[1])
                # A real local or transitive read, or an unknown indirect
                # observer, must still require the corresponding input(s).
                missing = {"read": 2, "forward": 1, "indirect": 2}.get(case, 0)
                assert args.count("__builtin_trap") == missing, text
                assert args.startswith("5, 7, ") and args.endswith(", 0x73"), text
                if not missing:
                    _, _, x2, x3, _ = args.split(", ")
                    assert x3 == "0", text
                    if case == "supplied":
                        assert int(x2, 0) == 23, text
                    elif x2 != "0":
                        # LLVMC may preserve the known arm of the X2 join.
                        values = re.findall(rf"(?m)^ +{re.escape(x2)} = (?:\(uint64_t\))?([^;]+);",
                                            text)
                        assert sorted(values) == ["0", "arg2"], text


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
    # The separately linked nVHE object prefixes the same entry points.
    # Some aliases retain only the position-independent spelling.
    fixtures = [
        ("clear_page", "__pi_clear_page", (0x19DF2420, 0x19DF6420, 0x19DFA420)),
        ("copy_page", "copy_page", (0x1D014440, 0x1D414440, 0x1D814440)),
        ("__memset", "__memset", (0x19C10443, 0x19C14443, 0x19C18443)),
        ("__memcpy", "__pi_memcpy", (0x1D010443, 0x1D410443, 0x1D810443)),
        ("__memmove", "memmove", (0x19010443, 0x19410443, 0x19810443)),
    ]
    for plain, hyp, sequence in fixtures:
        for name in (plain, "__kvm_nvhe_" + hyp):
            at = start + 0x100
            # Page routines materialize their count. Pointer-returning
            # interfaces copy x0 to the updated destination, preserving x0.
            setup = {"clear_page": 0xD2820001, "copy_page": 0xD2820002}.get(plain, 0xAA0003E3)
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
                if name == plain and name.startswith("__"):
                    labels.insert(0, (name[2:], 0x12, 1, at, size))
                elif name != plain and plain.startswith("__") and hyp.startswith("__"):
                    # nVHE also exports an unsized public alias at this
                    # entry, which can be preferred for display.
                    labels.insert(0, ("__kvm_nvhe_" + plain[2:], 0x12, 1, at, 0))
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
                if plain == "__memset":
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


def check_closed_return_entries(neverd, folder):
    # No BL, prologue, FDE or BTI. The public labels and the closed body
    # establish each boundary. The .hyp.text namespace also has local calls.
    start, base = 0x2500, 0x690000
    first, second, local, alias, owner, inner = 0x300, 0x308, 0x380, 0x388, 0x390, 0x398
    external, data, cold, tail, hyp, end = 0x3A0, 0x3A8, 0x3B4, 0x3BC, 0x400, 0x408
    labels = [(first, "Tshort_public"), (second, "Ttwo_results"),
              (local - 4, "tpadding_end"), (local, "tinner"), (alias, "tlocal_alias"),
              (alias, "tsecond_alias"), (owner, "Towner"),
              (inner, "Tsecond_result"), (external, "Tleaves_owner"), (data, "Twith_data"),
              (cold, "Towner.cold"), (tail, "Tfragment"), (hyp - 4, "T__hyp_text_start"),
              (hyp, "t__kvm_nvhe_private_call"), (end, "T__hyp_text_end"),
              (end + 8, "t__kvm_nvhe_outside"), (end + 16, "Tafter_hyp")]
    image = make_image(start, contexts=True, extra_symbols=labels,
                       symbol_prefixes=("Tshort_", "t__kvm_nvhe_"))
    struct.pack_into("<3I", image, first - 4, RET, 0xD2800540, RET)
    struct.pack_into("<5I", image, second, cbz_w1(second, second + 12), add_w0(1),
                     RET, add_w0(2), RET)
    struct.pack_into("<5I", image, local - 4, RET, ADD, RET, ADD, RET)
    # Along the taken edge the first result's RET is bypassed. Do not
    # split off the second result, even if its name is global.
    struct.pack_into("<4I", image, owner, cbz_w1(owner, inner), RET, ADD, RET)
    struct.pack_into("<5I", image, external, cbz_w1(external, tail), RET, ADD, 1, RET)
    struct.pack_into("<4I", image, cold, ADD, RET, ADD, ADD)
    struct.pack_into("<3I", image, hyp - 4, RET, ADD, RET)
    struct.pack_into("<4I", image, end, ADD, RET, ADD, RET)
    path = folder / "closed.Image"
    path.write_bytes(image)
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    entries = {int(f["addr"], 16) - base: f for f in json.loads(subprocess.check_output(
        [neverd, "funcs", *opts, "--json"]))}
    for at, size in ((first, 8), (second, 20), (hyp, 8)):
        assert at in entries and entries[at]["size"] == size, (hex(at), entries.get(at))
    for at in (local, alias, owner, inner, external, data, cold, tail, end, end + 8):
        assert at not in entries, (hex(at), entries.get(at))
    for text in kernel_sources(neverd, opts, base + first, folder / "closed.c"):
        assert "short_public(" in text and "__builtin_trap" not in text, text
        assert re.search(r"return (?:42|0x2a)\b", text, re.I), text


def check_signature_replacement_bound(neverd, folder):
    # An ABI gives an entry but no extent. Preserve an independent bound
    # supplied by the function's own alternatives without treating another
    # typed entry's entire kallsyms gap as its body.
    start, entry, other, after = 0x1800, 0x500, 0x600, 0x700
    storage = entry + 16
    symbols = [(entry, "Tkernel_neon_begin"), (other, "Tipi_setup"),
               (after, "Tnext_routine")]
    data = make_image(start, extra_symbols=symbols,
                      symbol_prefixes=("Tkernel_neon_", "Tipi_set"),
                      extra_records=[(entry + 4, storage, 9, 4)])
    struct.pack_into("<5I", data, entry, PACIASP, NOP, AUTIASP, RET, ISB)
    struct.pack_into("<4I", data, other, PACIASP, NOP, AUTIASP, RET)
    struct.pack_into("<2I", data, after, BTI, RET)
    path = folder / "typed-alternatives.Image"
    path.write_bytes(data)
    base = 0x510000
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
    sizes = {int(r["addr"], 16) - base: r["size"] for r in rows}
    assert sizes[entry] == storage - entry and storage not in sizes, sizes
    assert sizes[other] == 0, sizes


def check_replacement_end(neverd, folder):
    # A run of replacements longer than the marker lookback can separate
    # the last RET from a real prologue. Require both the storage boundary
    # and an independent named entry, never a marker inside the storage.
    start, code, storage = 0x2800, 0x1100, 0x1700
    span = 2 * 132
    real, anonymous, plain = (storage + span + n * 0x200 for n in range(3))
    path = folder / "storage-end.Image"
    data = make_image(start, extra_symbols=[(real, "tpacked_after_storage"),
                                             (plain, "Tunrelated_marker"),
                                             (plain + 16, "Tafter_marker")])
    for index, at in enumerate((real, anonymous, plain)):
        old, repl = code + index * 0x200, at - span
        struct.pack_into("<66I", data, old, *([NOP] * 66))
        struct.pack_into("<67I", data, repl - 4, RET, *([0xD500419F] * 66))
        struct.pack_into("<4I", data, at, PACIASP, ADD, AUTIASP, RET)
        if at == plain:
            continue
        for j in range(2):
            pos = start + TABLE_OFFSET + 12 * (2 * index + j)
            struct.pack_into("<iiHBB", data, pos, old + j * 132 - pos,
                             repl + j * 132 - (pos + 4), 5, 132, 132)
    struct.pack_into("<I", data, real - 132, PACIASP)
    path.write_bytes(data)
    entries = {int(f["addr"], 16) for f in json.loads(subprocess.check_output(
        [neverd, "funcs", str(path), "--loader=binary", "--processor=aarch64", "--json"]))}
    assert real in entries, hex(real)
    assert not entries.intersection((real - 132, anonymous, plain)), entries


def guest_frame_words(panic, end, *, elr=False, wrong_elr=False):
    eret = 0xD69F03E0
    words = [BTI, 0x90000002, 0x91000041, 0xD53CD042, 0x8B020021, 0xF9004832,
             0xA94EFBBD, eret, 0xD503379F, ISB]
    if elr:
        words.extend((0x90000001, 0x91000020, 0xD53CD041, 0x8B010000, 0xF9436000,
                      0xD51C4021 if wrong_elr else 0xD51C4020))
    words.extend((0x90000000, 0x91000001, 0xD53CD040, 0x8B000021, 0xF9438C20, 0xB5000040,
                  branch(panic + 24, end), 0x90000001, 0x91000020, 0xD53CD041, 0x8B010000,
                  NOP, 0x10000001 | ((end - panic - 48) // 4) << 5, 0xF9007801,
                  0x90000001, 0x91000020, 0xD53CD041, 0x8B010000, 0x91000000, 0xF9438C01,
                  0x91040021, NOP, 0xA9010C22, 0xA8C10FE2, 0xA9000C22,
                  0xD53C4022, 0xD53C5203, 0xD53C4004, 0xAA0003E5, 0xD50344FF,
                  ISB, 0xD50344DF, RET, 0xD50344DF, 0xD2B00000, 0xD51C4022,
                  0xD51C5203, 0xD51C4004, 0xAA050000, RET))
    return words


def put_fpsimd_pair(data, save, restore):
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
        put_fpsimd_pair(data, save, restore)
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

    def verify_cfg(valid):
        graph = json.loads(subprocess.check_output(
            [neverd, "cfg", *opts, f"--func={base + leave:#x}", "--json"]))
        starts = {n["id"]: int(n["start"], 16) - base for n in graph["nodes"]}
        exceptional = {(starts[e["from"]], starts[e["to"]]) for e in graph["edges"]
                       if e["type"] == "exception"}
        if not valid:
            assert not exceptional and fixup not in starts.values(), graph
            return
        assert exceptional == {(first, fixup), (last, fixup)}, graph
        assert all(starts[e["to"]] != fixup or e["type"] == "exception"
                   for e in graph["edges"]), graph
        ends = {starts[n["id"]]: int(n["end"], 16) - base for n in graph["nodes"]}
        assert ends[first] == last and ends[fixup] == save, graph
        assert max(ends.values()) == save, graph
        dot = subprocess.check_output(
            [neverd, "cfg", *opts, f"--func={base + leave:#x}", "--dot"], text=True)
        assert dot.count('style=dashed,label="exception"') == 2, dot

    # A pair of names alone, or two records that disagree on their target,
    # must not extend the exit past its ordinary return into the fixup.
    for case in ("absent", "mismatch", "global", "other-context", "duplicate", "branch"):
        entries = fixture(case)
        assert entries[leave]["size"] <= fixup - leave, (case, entries[leave])
        verify_cfg(False)
        for text in kernel_sources(neverd, opts, base + leave, output):
            assert "__kvm_ex_table" not in text and "msr elr_el2" not in text.lower(), text

    entries = fixture("valid")
    verify_cfg(True)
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
                                    frame_ranges=[(cold, 8)]))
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


def check_cold_entry_evidence(neverd, folder):
    """An independent call or entry outweighs a round trip without split bounds."""
    start, base, cold, owner, table = 0x3000, 0x610000, 0x1000, 0x1200, 0x1800
    peer = owner + 0x60
    ranges = [(cold, 8), (owner, 20), (peer, 24)]
    frames = kernel_frame_table(table, ranges)
    for elf in (True, False):
        path = folder / ("unmarked.elf" if elf else "unmarked.Image")
        opts = [str(path)]
        if not elf:
            opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
        for case in ("rejoin", "call", "inner-call", "alias", "second-owner"):
            labels = [(cold, "tslow.cold"), (cold + 8, "Tafter_cold"),
                      (owner, "tslow"), (owner + 20, "Tnext"),
                      (peer, "Tpeer"), (peer + 24, "Tafter_peer"),
                      (table, "R__eh_frame_start"),
                      (table + len(frames), "R__eh_frame_end")]
            symbols = [("slow.cold", 0, 1, cold, 8), ("slow", 2, 1, owner, 20),
                       ("peer", 0x12, 1, peer, 24)]
            edge = NOP
            if case == "alias":
                labels.append((cold, "Tindependent"))
                symbols.append(("independent", 0x12, 1, cold, 8))
            elif case == "second-owner":
                edge = cbz_w1(peer + 8, cold)
            elif case in ("call", "inner-call"):
                target = cold if case == "call" else cold + 4
                edge = branch(peer + 8, target) | 1 << 31
            data = make_image(start, contexts=True, version="6.18.0", extra_symbols=labels)
            struct.pack_into("<Q", data, 16, 0x8000)
            data[table:table + len(frames)] = frames
            struct.pack_into("<5I", data, owner, BTI, cbz_w1(owner + 4, owner + 16),
                             add_w0(5), RET, branch(owner + 16, cold))
            struct.pack_into("<2I", data, cold, add_w0(37), branch(cold + 4, owner + 8))
            struct.pack_into("<6I", data, peer, BTI, PUSH_LR, edge, POP_LR, NOP, RET)
            path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=symbols,
                                       frame_ranges=ranges) if elf else data)
            entries = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
            addresses = {int(row["addr"], 16) - base for row in entries}
            assert owner in addresses, (elf, case, addresses)
            if case in ("call", "alias", "rejoin"):
                assert (cold in addresses) == (case != "rejoin"), (elf, case, addresses)
            else:
                # Neither a call to the second instruction nor a second
                # owner proves the first word is independently callable.
                # Both rule out replaying the entire part as slow's frame.
                for text in kernel_sources(neverd, opts, base + cold, folder / "unowned.c"):
                    assert "naked" not in text and "__builtin_trap" not in text, text
            if case == "rejoin":
                for text in kernel_sources(neverd, opts, base + owner, folder / "unmarked.c"):
                    assert "slow_cold(" not in text and "__builtin_trap" not in text, text
                    assert re.search(r"\+ (?:0x25|37)\b", text), text


def check_split_frames(neverd, folder):
    # A PAC prologue belongs to the slow path. Some paths jump back to
    # the shared epilogue; others return from the split section itself.
    start, base, cold, owner, table = 0x3000, 0x520000, 0x1000, 0x1200, 0x1800
    output = folder / "split-frame.c"
    for elf in (True, False):
        path = folder / ("split-frame.vmlinux" if elf else "split-frame.Image")
        opts = [str(path)]
        if not elf:
            opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
        for case in ("rejoin", "return", "missing", "call", "alias", "mismatch", "no-owner",
                     "overlap", "plain-alias", "shared", "ambiguous", "two-arms",
                     "inner-call", "inner-alias", "conditional-owner", "wide-condition",
                     "patch", "patch-peer", "jump-peer", "gap-data"):
            name = "other.cold" if case == "mismatch" else "slow.cold"
            ranges = [(cold, 24)]
            if case != "no-owner":
                ranges.append((owner, 20))
            # Static functions of the same name can occur in multiple files.
            another = owner + 0x60
            second = "slow" if case in ("rejoin", "ambiguous") else "neighbor"
            ranges.append((another, 8))
            frames = kernel_frame_table(table, ranges)
            bounds = [(cold - 12, "__split_text_start")]
            if case == "shared":
                bounds = [(cold, "__entry_text_end"), (cold, "__split_text_start")]
            if case != "missing":
                bounds.append((cold + 24, "__split_text_end"))
            labels = [(addr, "T" + label) for addr, label in bounds]
            labels.extend([(cold, "t" + name), (owner, "tslow"), (owner + 24, "Tnext"),
                           (another, "t" + second),
                           (table, "R__eh_frame_start"),
                           (table + len(frames), "R__eh_frame_end")])
            symbols = [(label, 0x10, 1, addr, 0) for addr, label in bounds]
            symbols.extend([("slow", 2, 1, owner, 20), (second, 2, 1, another, 8),
                            (name, 0, 1, cold, 24)])
            keys = table + 0x200
            if case == "jump-peer":
                for address, label in ((keys, "__start___jump_table"),
                                       (keys + 16, "__stop___jump_table")):
                    labels.append((address, "D" + label))
                    symbols.append((label, 0x10, 1, address, 0))
            if case in ("alias", "plain-alias"):
                labels.append((cold, "Tindependent"))
                symbols.append(("independent", 0x12, 1, cold, 24))
            if case == "inner-alias":
                labels.append((cold + 4, "Tcallable"))
                symbols.append(("callable", 0x12, 1, cold + 4, 20))
            data = make_image(start, contexts=True, version="6.18.0", extra_symbols=labels)
            struct.pack_into("<Q", data, 16, 0x8000)
            # Replacement storage may sit between frames, never inside one.
            field = start + CONTEXT_TABLE_OFFSET + 4
            storage = cold + 8 if case == "overlap" else cold - 8
            struct.pack_into("<i", data, field, storage - field)
            struct.pack_into("<I", data, cold - 8, 0xF94003F4)
            data[table:table + len(frames)] = frames
            struct.pack_into("<5I", data, owner, BTI, cbz_w1(owner + 4, owner + 16),
                             add_w0(5), RET, branch(owner + 16, cold))
            struct.pack_into("<2I", data, another, BTI,
                             branch(another + 4, cold) if case == "ambiguous" else RET)
            if case == "conditional-owner":
                struct.pack_into("<I", data, another + 4, cbz_w1(another + 4, cold))
            if case == "wide-condition":
                # Bit 31 is set in CBZ X1 as well as in BL.
                struct.pack_into("<I", data, owner + 4, cbz_w1(owner + 4, cold) | 1 << 31)
                struct.pack_into("<I", data, owner + 16, RET)
            if case == "gap-data":
                # A type word between frames can decode as a conditional branch.
                struct.pack_into("<I", data, another - 4, cbz_w1(another - 4, cold))
                symbols.extend([("$d", 0, 1, another - 4, 0), ("$x", 0, 1, another, 0)])
            if case == "jump-peer":
                struct.pack_into("<I", data, another + 4, NOP)
                struct.pack_into("<iiq", data, keys, another + 4 - keys,
                                 cold - keys - 4, 0x100 - 8)
            if case in ("patch", "patch-peer"):
                # The B lives before both frames, but runs at the patched site.
                site = owner + 4 if case == "patch" else another + 4
                if case == "patch":
                    struct.pack_into("<I", data, owner + 16, RET)
                store, record = 0x880, start + CONTEXT_TABLE_OFFSET
                struct.pack_into("<I", data, site, NOP)
                struct.pack_into("<I", data, store, branch(store, cold))
                struct.pack_into("<iiHBB", data, record, site - record,
                                 store - record - 4, 37, 4, 4)
            final = RET if case == "return" else branch(cold + 20, owner + 8)
            struct.pack_into("<7I", data, cold - 4, RET, PACIASP, 0xA9BF7BFD,
                             add_w0(37), 0xA8C17BFD, AUTIASP, final)
            if case == "plain-alias":
                # A plain round trip must not hide a separately callable alias.
                struct.pack_into("<6I", data, cold, NOP, NOP, add_w0(37), NOP, NOP, final)
            if case == "call":
                struct.pack_into("<I", data, owner + 24, branch(owner + 24, cold) | 1 << 31)
            two_arms = case in ("two-arms", "inner-call", "inner-alias")
            if two_arms:
                # The owner jumps to two different offsets in one cold FDE.
                # A signed slow path after the first return is not a call.
                struct.pack_into("<I", data, owner + 8, branch(owner + 8, cold + 4))
                struct.pack_into("<6I", data, cold, RET, PACIASP, add_w0(37), NOP, AUTIASP, RET)
                if case == "inner-call":
                    struct.pack_into("<I", data, another + 4, branch(another + 4, cold + 4) | 1 << 31)
            path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=symbols,
                                       frame_ranges=ranges) if elf else data)
            entries = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
            addresses = {int(row["addr"], 16) - base for row in entries}
            continuation = case in ("rejoin", "return", "shared", "two-arms", "wide-condition",
                                    "patch", "gap-data")
            # ELF may keep the two callable paths in one unwind range.
            at = cold + 4 if two_arms and not (elf and case == "inner-call") else cold
            assert owner in addresses and (at in addresses) != continuation, (elf, case, addresses)
            if continuation:
                for source in kernel_sources(neverd, opts, base + owner, output):
                    assert "slow_cold(" not in source and "__builtin_trap" not in source, source
                    assert re.search(r"\b(?:0x25|37|0x2A|42)\b", source), source


def check_split_calls(neverd, folder):
    # The slow invocation starts in a second FDE, with x0 and x1 still live.
    # Vary the field offsets and use x9 instead of the usual x8.
    start, base, table = 0x3000, 0x630000, 0x1800
    cold, notify, check, kill, rcu = 0x1000, 0x1018, 0x1200, 0x1240, 0x1280
    output = folder / "split-calls.c"
    funcs = [(check, 32, "check_class_changing"), (kill, 20, "kill_fasync"),
             (rcu, 16, "kill_fasync_rcu")]
    parts = [(cold, 24, "check_class_changing.cold"), (notify, 28, "kill_fasync.cold")]
    bounds = [(cold, "__split_text_start"), (notify + 28, "__split_text_end")]
    ranges = [(a, n) for a, n, _ in parts + funcs]
    frames = kernel_frame_table(table, ranges)
    symbols = [(n, 0x12, 1, a, s) for a, s, n in funcs]
    symbols.extend((n, 0, 1, a, s) for a, s, n in parts)
    symbols.extend((n, 0x10, 1, a, 0) for a, n in bounds)
    labels = [(a, "T" + n) for a, _, n in funcs]
    labels.extend((a, "t" + n) for a, _, n in parts)
    labels.extend((a, "T" + n) for a, n in bounds)
    labels.extend([(table, "R__eh_frame_start"), (table + len(frames), "R__eh_frame_end")])
    for elf in (True, False):
        path = folder / ("split-calls.vmlinux" if elf else "split-calls.Image")
        opts = [str(path)]
        if not elf:
            opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
        data = make_image(start, contexts=True, version="6.18.0", extra_symbols=labels)
        struct.pack_into("<Q", data, 16, 0x8000)
        data[table:table + len(frames)] = frames
        struct.pack_into("<8I", data, check, BTI, 0xF9400C29, 0xEB09005F, 0x54000060,
                         0xF9401D29, 0xB5000049, RET, branch(check + 28, cold))
        struct.pack_into("<6I", data, cold, PACIASP, 0xA9BF7BFD, 0xD63F0120,
                         0xA8C17BFD, AUTIASP, branch(cold + 20, check + 24))
        struct.pack_into("<5I", data, kill, BTI, 0xF9400008, 0xB5000048, RET,
                         branch(kill + 16, notify))
        struct.pack_into("<7I", data, notify, PACIASP, 0xA9BF7BFD, 0xAA0803E0,
                         branch(notify + 12, rcu) | 1 << 31, 0xA8C17BFD, AUTIASP,
                         branch(notify + 24, kill + 12))
        struct.pack_into("<4I", data, rcu, BTI, 0xB9000001, 0xB9000402, RET)

        def write():
            path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=symbols,
                                       frame_ranges=ranges) if elf else data)

        write()
        for text in kernel_sources(neverd, opts, base + check, output):
            assert "void check_class_changing(" in text and "__builtin_trap" not in text, text
            call = re.search(r"(?m)^\s*__neverd_aarch64_raw_call\(\(\(void \(\*\)"
                             r"[^;]+?\)\)\)\(([^,;]+), ([^,;]+)\);", text)
            assert call, text
            for arg, name in zip(call.groups(), ("runqueue", "p")):
                # Allow casts and LLVM's local pointer-to-integer copy, but
                # check the actuals, not just the types in the callee cast.
                copies = re.findall(r"(?m)^\s*(\w+) = (?:\(\w+\*?\))*" + name + ";", text)
                assert {name, *copies}.intersection(re.findall(r"\w+", arg)), text
        for text in kernel_sources(neverd, opts, base + kill, output):
            assert "void kill_fasync(" in text and "__builtin_trap" not in text, text
            assert re.search(r"(?m)^\s*kill_fasync_rcu\([^,;]+, [^,;]*\bsig\b[^,;]*, "
                             r"[^,;]*\bband\b[^,;]*\);", text), text
        # Neither an unrelated comparison nor an overwritten call target
        # proves this particular scheduler callback.
        for clobbered in (False, True):
            struct.pack_into("<I", data, check + 8, 0xEB09005F if clobbered else 0xEB09007F)
            if clobbered:
                struct.pack_into("<I", data, cold, 0xAA0303E9)  # mov x9, x3
                struct.pack_into("<I", data, cold + 16, NOP)
            write()
            for text in kernel_sources(neverd, opts, base + check, output):
                assert not re.search(r"__neverd_aarch64_raw_call\(\(\(void \(\*\)", text), text


def check_stripped_host_calls(neverd, folder):
    # On Android 13 the nVHE handler names need not be in kallsyms.
    # PREL32s point at pointer slots in .hyp.rodata, not at the handlers.
    path = folder / "host-calls.Image"
    start, entry, text, table, reloc = 0x3000, 0x800, 0x1000, 0x1250, 0x1600
    base, link = 0x5F0000, 0xFFFF800012000000
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    symbols = [(entry, "Thost_call"), (text, "T__hyp_text_start"),
               (text + 128, "T__hyp_text_end"), (table - 16, "D__hyp_rodata_start"),
               (table + 256, "D__hyp_rodata_end"), (reloc, "R__hyp_reloc_begin"),
               (reloc + 31 * 4, "R__hyp_reloc_end")]
    for version, slot, case in (("5.10.0-android12-1", 18, "indexed"),
                                ("5.10.0-android12-1", 18, "clobber"),
                                ("5.10.0-android13-1", 4, "indexed"),
                                ("5.15.0-android13-2", 21, "indexed"),
                                ("5.15.0-android13-2", 21, "hole"),
                                ("5.15.0-android14-1", 21, "other")):
        data = make_image(start, version=version, extra_symbols=symbols)
        # mov w0, #slot; ldr w1, [x1,x2]; movk w0, #0xc600, lsl #16; hvc #0
        load = 0xB8626820 if case == "clobber" else 0xB8626821
        struct.pack_into("<6I", data, entry, BTI, 0x52800000 | slot << 5,
                         load, 0x72B8C000, 0xD4000002, RET)
        for i in range(1, 32):
            field, record = table + 8 * i, reloc + 4 * (i - 1)
            struct.pack_into("<i", data, record, field - record)
            struct.pack_into("<Q", data, field, link + text + 4 * i)
            struct.pack_into("<I", data, text + 4 * i, RET)
        if case == "hole":
            struct.pack_into("<i", data, reloc + 4 * (slot - 1), 0)
        path.write_bytes(data)
        for src in kernel_sources(neverd, opts, base + entry, folder / "host.c"):
            assert '"hvc #0' in src and ' __asm__("x1")' in src, src
            assert (' __asm__("x6")' in src) == (case != "indexed"), (version, case, src)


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


def check_narrow_result_spill(neverd, folder):
    # A byte declaration cannot by itself reconstruct STR X0. MOV W0,#1
    # defines every bit. MOV W0,#257 has the same byte but not the same X0.
    entry, check = 0x700, 0x800
    call = [0xA9BF7BF3, 0xAA0103F3, branch(entry + 8, check) | 1 << 31,
            0xF9000260, 0xA8C17BF3, RET]  # X19=X1; BL; STR X0,[X19]
    # On the non-null arm LDRB clears the rest of X0. LDRSB into W0
    # and LDRH can both leave bits 8..31 set despite the byte signature.
    for case, write, complete in (("byte", 0x52800020, True),
                                  ("dirty", 0x52802020, False),
                                  ("ldrb", 0x39400000, True),
                                  ("ldrsb", 0x39C00000, False),
                                  ("ldrh", 0x79400000, False)):
        body = [BTI, 0xB5000060, 0x52800020, RET, write, RET]
        bodies = [(entry, "save_validation", call),
                  (check, "__list_del_entry_valid_or_report", body)]
        for opts, base in kernel_body_pairs(folder, "narrow-" + case, bodies, version="6.6.0"):
            for src in kernel_sources(neverd, opts, base + entry, folder / "narrow.c"):
                assert re.search(r"^ +.*\b__list_del_entry_valid_or_report\(", src, re.M), src
                assert re.search(r"\*\([^;\n]+64_t\s*\*\)[^;\n]+ = ", src), src
                assert ("no recovered" in src) == (not complete), src
                assert ("__builtin_trap" in src) == (not complete), src


def check_frame_bounded_preservation(neverd, folder):
    """A following type word must not participate in a callee's register proof."""
    start, caller, target, table, base = 0x1800, 0x600, 0x700, 0xC00, 0xA30000
    saved = (PACIASP, 0xF81B0FEF, 0xA90137EE, 0xA9022FEC, 0xA90327EA,
             0xA9047BFD, 0xD2800029, 0x52800020, 0xA9447BFD,
             0xA94327EA, 0xA9422FEC, 0xA94137EE, 0xF84507EF, AUTIASP, RET)
    atomic = (0xF81F0FE8, 0xF9800031, 0x885F7C30, 0x0B000211, 0x8808FC31,
              0x35FFFFA8, 0xD5033BBF, 0x2A1003E0, 0xF84107E8, RET)
    call = branch(caller + 8, target) | 1 << 31
    for name, body, spill, store in (
            ("__list_del_entry_valid_or_report", saved, 0xAA0003E9, 0xF9000129),
            ("__ll_sc_atomic_fetch_add", atomic, 0xAA0203E8, 0xB9000100)):
        following = target + 4 * (len(body) + 1)
        records = bytearray.fromhex("10000000 00000000 017a5200 017c1e01 1b0c1f00")
        for at, size in ((target, 4 * len(body)), (following, 8)):
            offset = len(records)
            records.extend(struct.pack("<IIiII", 16, offset + 4,
                                       at - (table + offset + 8), size, 0))
        for framed in (True, False):
            symbols = [(caller, "Tcaller"), (target, "T" + name), (following, "Tnext")]
            if framed:
                symbols.extend([(table, "R__eh_frame_start"),
                                (table + len(records), "R__eh_frame_end")])
            data = make_image(start, version="6.18.0", extra_symbols=symbols)
            data[table:table + len(records)] = records
            struct.pack_into("<6I", data, caller, PUSH_LR, spill, call, store, POP_LR, RET)
            # A type word can look like a conditional branch out of the function.
            struct.pack_into(f"<{len(body) + 3}I", data, target, *body, 0xB7D9FB61, BTI, RET)
            path = folder / "saved.Image"
            path.write_bytes(data)
            opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
            for text in kernel_sources(neverd, opts, base + caller, folder / "saved.c"):
                assert name in text, text
                if framed:
                    assert "__builtin_trap" not in text, text
                else:
                    assert "__builtin_trap" in text, text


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


def check_file_ioctl(neverd, folder):
    # Ordinary commands forward the incoming W1 unchanged. A compat command
    # writes W1 (zero-extending to X1). Only the low word is a call input.
    start, base = 0x1000, 0x590000
    caller, target, other = 0x300, 0x400, 0x500
    output = folder / "ioctl.c"
    for elf in (False, True):
        path = folder / ("ioctl.elf" if elf else "ioctl.Image")
        calls = [BTI, PUSH_LR, cbz_w1(caller + 8, caller + 16), 0x528CC041,  # mov w1, #0x6602
                 0x92407C42, branch(caller + 20, target) | 1 << 31, POP_LR, RET]
        funcs = [(caller, "Text4_compat_ioctl", calls),
                 (target, "t__ext4_ioctl", [BTI, 0x8B214040, RET]),  # add x0, x2, w1, uxtw
                 (other, "Tunrelated_ioctl", [BTI, 0xAA0103E0, RET])]
        data = make_image(start, contexts=True,
                          extra_symbols=[(at, name) for at, name, _ in funcs],
                          symbol_prefixes=("Text4_compat_", "t__ext4_"))
        for at, _, words in funcs:
            struct.pack_into(f"<{len(words)}I", data, at, *words)
        path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=[
            (name[1:], 0x12 if name[0] == "T" else 2, 1, at, 4 * len(words))
            for at, name, words in funcs]) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        for text in kernel_sources(neverd, opts, base + caller, output):
            assert "__builtin_trap" not in text and "no recovered" not in text, text
            assert re.search(r"ext4_compat_ioctl\([^,]*,\s*uint32_t \w+,\s*uint64_t \w+\)", text), text
            assert "__ext4_ioctl(" in text, text
        for text in kernel_sources(neverd, opts, base + other, output):
            assert not re.search(r"ioctl\([^,]*,\s*uint32_t", text), text
            assert "no recovered" not in text and "__builtin_trap" not in text, text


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
             "ct_idle_enter", "ct_idle_exit", "schedule_preempt_disabled",
             "amu_scale_freq_tick", "update_freq_counters_refs",
             "flush_smp_call_function_queue")
    helpers = [(start + 0x170 + i * 16, name) for i, name in enumerate(names)]
    choose, select, expired = start + 0x120, start + 0x260, start + 0x280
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
            if name == "schedule_preempt_disabled":
                # A mutex retry can arrive with a stale x0. The scheduler
                # consumes neither this value nor the previous call's result.
                ops.append(0xD2800AA0)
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
                                           "Tpreempt_schedule", "Tschedule_",
                                           "Trcu_nocb_", "Tflush_smp_call_function_",
                                           "Tct_idle_", "Ttick_check_", "Tamu_scale_",
                                           "Tupdate_freq_"))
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

    # No per-CPU displacement: the address is the counter itself. Even
    # STXR alone needs its storage; the returned status is not a pointer.
    fixed = 0x10000009 | (((counter - caller) >> 2) << 5)  # adr x9, counter
    for kind, ops, builtin in (
        ("retry", exclusive, "__builtin_arm_ldrex("),
        ("load", (0x885FFD28,), "__builtin_arm_ldaex("),
        ("store", (0x880B7D20,), "__builtin_arm_strex("),
    ):
        code = (fixed, *ops, RET)
        struct.pack_into(f"<{len(code)}I", data, caller, *code)
        path = folder / f"counter-{kind}.Image"
        path.write_bytes(data)
        opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
        for i, text in enumerate(kernel_sources(neverd, opts, base + caller, folder / "counter.c")):
            assert builtin in text and "__builtin_trap" not in text, text
            if i == 0:
                storage = f"g_{base + counter:X}_bytes"
                assert f"&{storage}[0]" in text, text
                align = re.search(rf"_Alignas\((\d+)\) unsigned char {storage}\[", text)
                assert align and int(align[1]) >= 4, text
            else:
                # The linked image base, not just the literal offset.
                assert re.search(rf"unk_{base:X}.*\+ 0x{counter:X}ULL", text), text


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
    # The first branch of each diamond leaves x0 unwritten. The other
    # calls a void helper or sets w0. Only the last join can return the
    # incoming x0; the first two load a new result through a fresh x0.
    joins = []
    for i, name in enumerate(("sample_after_call", "sample_after_move", "select_value")):
        at = start + 0x1E0 + i * 0x40
        result = () if i == 2 else (0xD5384100, 0xB9400000)  # mrs x0, sp_el0; ldr w0, [x0]
        code = (BTI, PUSH_LR, 0xD5384109, 0xB4000049,  # mrs x9, sp_el0; cbz x9, join
                branch(at + 16, helper) | 1 << 31 if i == 0 else 0x52800020,
                *result, POP_LR, RET)
        caller = at + 4 * len(code)
        call = (BTI, PUSH_LR, 0x52800040 if i == 2 else branch(caller + 8, helper) | 1 << 31,
                branch(caller + 12, at) | 1 << 31, add_w0(3), POP_LR, RET)
        functions.extend(((at, "T" + name, code), (caller, "Tinvoke_" + name, call)))
        joins.append((at, caller, name, i == 2))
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
    for at, caller, name, takes_x0 in joins:
        symbol = rf"(?:{name}|sub_{base + at:X})"
        for text in kernel_sources(neverd, opts, base + at, folder / "join.c"):
            params = r"[^)]*arg0" if takes_x0 else r"(?:void)?"
            assert re.search(rf"\b{symbol}\({params}\)\s*\{{", text), text
            assert "__builtin_trap" not in text, text
        for text in kernel_sources(neverd, opts, base + caller, folder / "invoke.c"):
            value = r"(?:\(\w+\))?2" if takes_x0 else ""
            assert re.search(rf"\b{symbol}\({value}\)", text), text
            assert "__builtin_trap" not in text, text


def check_kernel_init_calls(neverd, folder):
    # Neither an argument of the outer callback nor a residual value in
    # W0 is forwarded down the zero-argument setup and lock chain.
    setup, enable, async_mode = 0x400, 0x480, 0x500
    lock, update, unlock, store_only = 0x580, 0x600, 0x680, 0x700

    def invoke(site, target):
        return branch(site, target) | (1 << 31)

    bodies = [
        (setup, "cpu_enable_mte", (BTI, PUSH_LR, invoke(setup + 8, enable), POP_LR, RET)),
        (enable, "kasan_init_hw_tags_cpu",
         (BTI, PUSH_LR, invoke(enable + 8, async_mode), POP_LR, RET)),
        (async_mode, "mte_enable_kernel_async",
         (BTI, 0xA9BE7BFD, 0xB90013FF,  # save LR and clear local key at sp+16
          invoke(async_mode + 12, lock), 0x910043E0,  # add x0,sp,#16
          invoke(async_mode + 20, update), invoke(async_mode + 24, unlock), 0xA8C27BFD, RET)),
        (lock, "cpus_read_lock", (BTI, 0x528000E0, RET)),
        (update, "static_key_enable_cpuslocked",
         (BTI, 0xB9400008, 0x11000508, 0xB9000008, RET)),  # ++*key
        (unlock, "cpus_read_unlock", (BTI, 0x528000E0, RET)),
        (store_only, "mte_enable_kernel_store_only", (BTI, 0x128002A0, RET)),
    ]
    for opts, base in kernel_body_pairs(folder, "init-clock-locks", bodies, version="6.18.0"):
        for pc, name, _ in bodies:
            if pc in (lock, update, unlock):
                continue
            for text in kernel_sources(neverd, opts, base + pc, folder / "init-clock-locks.c"):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                if pc == store_only:
                    assert re.search(rf"int32_t {name}\((?:void)?\) \{{", text), text
                    assert re.search(r"return [^;]+;", text), text
                    continue
                assert not re.search(r"\breturn\s+[^;]", text), text
                if pc == setup:
                    assert "void cpu_enable_mte(arm64_cpu_capabilities*" in text, text
                    assert "kasan_init_hw_tags_cpu();" in text, text
                elif pc == enable:
                    assert "mte_enable_kernel_async();" in text, text
                else:
                    assert re.search(r"static_key_enable_cpuslocked\(static_key\*", text), text
                    assert re.search(r"cpus_read_lock\(\);[^{}]*static_key_enable_cpuslocked\("
                                     r"[^;]+\);[^{}]*cpus_read_unlock\(\);", text), text


def check_clock_event_calls(neverd, folder):
    # stop and del can leave hrtimer_cancel's status in W0, but the perf
    # callback type still takes event and flags and returns void. In contrast
    # the add callback has a signed result, not a pointer-sized return.
    suffix = "0123456789abcdef" * 2
    timer = 0x680
    bodies = []
    for pc, name in ((0x400, "task_clock_event_stop$" + suffix),
                     (0x480, "cpu_clock_event_del." + suffix),
                     (0x500, "task_clock_event_add"),
                     (0x580, "cpu_clock_event_stop." + suffix[:-1])):
        bodies.append((pc, name, (BTI, PUSH_LR, 0x91002000,
                                  branch(pc + 12, timer) | (1 << 31), POP_LR, RET)))
    bodies.append((timer, "hrtimer_cancel", (BTI, 0xB9400000, RET)))
    for opts, base in kernel_body_pairs(folder, "clock-events", bodies,
                                        symbol_prefixes=("Ttask_clock_event_",)):
        for pc, name, _ in bodies[:-1]:
            for text in kernel_sources(neverd, opts, base + pc, folder / "clock-events.c"):
                args = "perf_event* event, int32_t flags"
                if name.endswith(suffix[:-1]):
                    assert args not in text, text
                    continue
                result = "int32_t" if name.endswith("_add") else "void"
                assert re.search(rf"\b{result} \w+\({re.escape(args)}\) \{{", text), text
                assert bool(re.search(r"\breturn\s+[^;]", text)) == (result == "int32_t"), text
                assert "__builtin_trap" not in text and "no recovered" not in text, text


def check_void_kernel_calls(neverd, folder):
    # An int result left in W0 by the last BL is not a result of its caller.
    cancel, check, fail = 0x580, 0x600, 0x680
    bodies = []
    for pc, name, ptr in ((0x400, "napi_disable", 0x91002000),  # add x0,x0,#8
                          (0x480, "tick_cancel_sched_timer", 0xD3407C00)):  # uxtw x0,w0
        body = (BTI, PUSH_LR, ptr, branch(pc + 12, cancel) | (1 << 31), POP_LR, RET)
        bodies.append((pc, name, body))
    # A permissive CFI handler can return. Do not discard its continuation
    # just because some other configurations call panic on this edge.
    bodies += [(cancel, "hrtimer_cancel", (BTI, 0xB9400000, RET)),
               (check, "__cfi_check",
                (BTI, 0xB4000100, 0xA9BF7BF3, 0xAA0103F3,  # cbz x0,ret; save; x19=x1
                 0xAA0203E0, branch(check + 20, fail) | (1 << 31),  # x0=x2; bl
                 0x528004A8, 0xB9000268, 0xA8C17BF3, RET)),  # *x19=37; restore
               (fail, "__cfi_check_fail", (BTI, 0xF9000020, RET)),
               (0x700, "scheduler_tick", (BTI, PUSH_LR, branch(0x708, 0x780) | 1 << 31,
                                           branch(0x70C, 0x800) | 1 << 31, POP_LR, RET)),
               (0x780, "topology_scale_freq_tick", (BTI, 0x528000E0, RET)),
               (0x800, "perf_event_task_tick", (BTI, 0x528000E0, RET))]
    parameters = {"napi_disable": "napi_struct* n",
                  "tick_cancel_sched_timer": "int32_t cpu",
                  "__cfi_check": "uint64_t type_id, void* target, void* diag"}
    for opts, base in kernel_body_pairs(folder, "kernel-void-calls", bodies):
        # A void helper clobbers W0; the next call does not consume it.
        for text in kernel_sources(neverd, opts, base + 0x700, folder / "tick.c"):
            assert re.search(r"void scheduler_tick\((?:void)?\) \{", text), text
            assert re.search(r"topology_scale_freq_tick\(\);\s+perf_event_task_tick\(\);",
                             text), text
            assert "__builtin_trap" not in text and "no recovered" not in text, text
        for pc, name, _ in bodies:
            if name not in parameters:
                continue
            for text in kernel_sources(neverd, opts, base + pc, folder / "kernel-void.c"):
                assert f"void {name}({parameters[name]}) {{" in text, text
                assert not re.search(r"\breturn\s+[^;]", text), text
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                if name == "__cfi_check":
                    assert re.search(r"__cfi_check_fail\([^;]*diag[^;]*target[^;]*\);"
                                     r"\s+\*[^;]*target[^;]*= (37|0x25);", text), text
                else:
                    assert re.search(r"^\s+hrtimer_cancel\(", text, re.M), text


def check_register_dispatch(neverd, folder):
    # Both dispatch on W0 + W1, but only the read produces a result.
    # The write ends at ISB, even when the selector survives in X0.
    suffix = "2e6a3481" * 4
    read, write, other = 0x500, 0x580, 0x600
    bodies = [
        (read, "read_wb_reg." + suffix,
         (BTI, 0x0B000028, 0x35000068, 0xD5300080, RET, 0xD5300180, RET)),
        (write, "write_wb_reg$" + suffix,
         (BTI, 0x0B000028, 0x35000068, 0xD5100082, 0x14000002,
          0xD5100182, 0xD5033FDF, RET)),
        (other, "write_wb_reg." + suffix[:-1], (BTI, 0x528000E0, RET)),
    ]
    for opts, base in kernel_body_pairs(
            folder, "register-dispatch", bodies,
            symbol_prefixes=("Tread_wb_", "Twrite_wb_")):
        for pc in (read, write, other):
            for text in kernel_sources(neverd, opts, base + pc, folder / "register.c"):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                if pc == other:
                    assert "return 7;" in text, text
                    continue
                assert "dbgbvr0_el1" in text and "dbgbvr1_el1" in text, text
                if pc == write:
                    assert re.search(r"void write_wb_reg\w*\(int32_t \w+, int32_t \w+, uint64_t \w+\)", text), text
                    assert "__isb(" in text and not re.search(r"\breturn\s+[^;]", text), text
                else:
                    assert re.search(r"uint64_t read_wb_reg\w*\(int32_t \w+, int32_t \w+\)", text), text
                    assert re.search(r"\breturn\s+[^;]", text), text


def check_efi_runtime_work(neverd, folder):
    # A worker receives a work_struct even when all its call state comes
    # from globals. The map and SIMD helpers take no arguments.
    worker = 0x400
    hooks = ("efi_virtmap_load", "__efi_fpsimd_begin",
             "__efi_fpsimd_end", "efi_virtmap_unload")
    helpers = [(0x500 + 0x40 * i, name, (BTI, RET)) for i, name in enumerate(hooks)]
    save, check = 0x680, 0x6C0
    calls = [branch(worker + 8 + 4 * i, pc) | (1 << 31)
             for i, (pc, _, _) in enumerate(helpers)]
    calls.extend((branch(worker + 24, save) | (1 << 31), 0xAA1F03E1,  # mov x1, xzr
                  branch(worker + 32, check) | (1 << 31)))
    bodies = [(worker, "efi_call_rts", (BTI, PUSH_LR, *calls, POP_LR, RET)),
              *helpers, (save, "efi_call_virt_save_flags", (BTI, 0xD53B4220, RET)),
              (check, "efi_call_virt_check_flags", (BTI, RET))]
    for opts, base in kernel_body_pairs(
            folder, "efi-work", bodies, symbol_prefixes=("Tefi_", "T__efi_")):
        for text in kernel_sources(neverd, opts, base + worker, folder / "efi-work.c"):
            assert "__builtin_trap" not in text and "no recovered" not in text, text
            assert "void efi_call_rts(work_struct* work)" in text, text
            assert not re.search(r"\breturn\s+[^;]", text), text
            for name in hooks:
                assert f"{name}();" in text, text
            assert "uint64_t efi_call_virt_save_flags(void)" in text, text
            assert "void efi_call_virt_check_flags(uint64_t, void*)" in text, text
            assert re.search(r"efi_call_virt_check_flags\([^,;]+, [^;]+\);",
                             text.split("/* neverd.entry:")[-1]), text


def check_efi_runtime_varargs(neverd, folder):
    # The physical wrapper shifts X2..X6. Calls to the individual
    # services supply different suffixes after (function, name).
    caller, wrapper, ro = 0x400, 0x600, 0x2000
    # Keep all three literals strictly inside the anonymous read-only run.
    services = b"\0set_time\0get_variable\0get_next_high_mono_count\0"
    services = services.ljust(48, b"\0") + b"set_time\0"

    def setup(pc, name, seed):
        # ADR X1, #service. A stale X6 also looks like a fifth argument.
        delta = ro + name - (pc + 4)
        return [0xD2E02000 | seed << 5,
                0x10000001 | (delta & 3) << 29 | (delta >> 2) << 5,
                *(0xD2E00000 | (0x100 + seed + r) << 5 | r for r in range(2, 7))]

    for case in ("direct", "shared", "different"):
        words = [BTI, PUSH_LR]
        if case == "direct":
            # The third spelling is boot-writable, not arity evidence.
            for offset in (1, services.index(b"get_variable"), 48):
                words.extend(setup(caller + 4 * len(words), offset, 0))
                words.append(branch(caller + 4 * len(words), wrapper) | (1 << 31))
        else:
            # Neither arm defines any argument in the common BL block.
            words.append(0xB4000000 | 9 << 5)  # cbz x0, second
            words.extend(setup(caller + 4 * len(words), 1, 1))
            words.append(0x14000008)  # b common
            second = b"get_next" if case == "shared" else b"get_variable"
            words.extend(setup(caller + 4 * len(words), services.index(second), 2))
            words.append(branch(caller + 4 * len(words), wrapper) | (1 << 31))
        words.extend((POP_LR, RET))
        bodies = [
            (caller, "invoke_runtime", words),
            (wrapper, "__efi_rt_asm_wrapper",
             (BTI, 0xAA0003E8, 0xAA0203E0, 0xAA0303E1, 0xAA0403E2,
              0xAA0503E3, 0xAA0603E4, 0xD61F0100)),  # br x8
        ]
        for elf, base in ((False, 0x641000), (True, 0x820000)):
            start = 0x1800 if elf else 0x2600
            labels = [(pc, "T" + name) for pc, name, _ in bodies]
            labels.extend(((ro, "R__start_rodata"), (ro + 48, "D__start_ro_after_init"),
                           (ro + 56, "D__end_ro_after_init"), (ro + 64, "R__end_rodata")))
            data = make_image(start, extra_symbols=labels)
            for pc, _, body in bodies:
                struct.pack_into(f"<{len(body)}I", data, pc, *body)
            if elf:
                path = folder / "efi-varargs.elf"
                symbols = [(name, 0x12, 1, pc, len(body) * 4) for pc, name, body in bodies]
                symbols.extend((("__start_rodata", 0x10, 5, ro, 0),
                                ("__start_ro_after_init", 0x10, 5, ro + 48, 0),
                                ("__end_ro_after_init", 0x10, 5, ro + 56, 0),
                                ("__end_rodata", 0x10, 5, ro + 64, 0)))
                path.write_bytes(linked_elf(data, start, base, rodata=services.ljust(64, b"\0"),
                                            extra_symbols=symbols))
                opts = [str(path)]
            else:
                path = folder / "efi-varargs.Image"
                data[ro:ro + len(services)] = services
                path.write_bytes(data)
                opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
            output = folder / "efi-call.c"
            sources = list(kernel_sources(neverd, opts, base + caller, output))
            if not elf:
                # A selected physical wrapper has just two named parameters.
                subprocess.run([neverd, "decompile", *opts, f"--func={base + caller:#x}",
                                "--callees", "-o", str(output)], check=True)
                sources.append(output.read_text())
                assert "naked" in sources[-1], sources[-1]
            for text in sources:
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                assert "__efi_rt_asm_wrapper(void*, int8_t*, ...)" in text, text
                calls = re.findall(r"^ +.*?__efi_rt_asm_wrapper\(([^;]+)\);", text, re.MULTILINE)
                counts = [call.count(",") + 1 for call in calls]
                if case == "direct":
                    assert counts == [3, 7, 7], text
                    if not elf:
                        # Direct arguments must use the same bounded storage
                        # as arguments merged into one variable at a join.
                        assert "get_next_high_mono_count" not in text, text
                else:
                    # All incoming names must agree before any of X2..X6
                    # can be dropped. HighC may duplicate the shared tail.
                    argc = 3 if case == "shared" else 7
                    assert counts in ([argc], [argc, argc]), text
                    if case == "shared" and not elf:
                        # An unrelated literal between two service names
                        # must not pull the surrounding rodata into HighC.
                        assert "get_variable" not in text, text


def check_pci_fixup_result(neverd, folder):
    # A skipped pass leaves the selector in W0. The other edge can finish
    # after a void call. Neither makes the fixup dispatcher return a value.
    fixup, other, caller, notify = 0x400, 0x480, 0x500, 0x580
    bodies = [
        (fixup, "pci_fixup_device", (
            BTI, PUSH_LR, 0x34000060, 0xB9000020,  # cbz w0,exit; str w0,[x1]
            branch(fixup + 16, notify) | (1 << 31), POP_LR, RET)),
        (other, "pci_fixup_device_counter", (BTI, 0x528000E0, RET)),
        (caller, "dispatch_fixup", (
            BTI, PUSH_LR, branch(caller + 8, fixup) | (1 << 31),
            0x528000E0, POP_LR, RET)),  # the caller really writes W0
        (notify, "schedule", (BTI, RET)),
    ]
    for opts, base in kernel_body_pairs(
            folder, "pci-fixup", bodies, symbol_prefixes=("Tpci_fixup_",)):
        for pc in (fixup, other, caller):
            for text in kernel_sources(neverd, opts, base + pc, folder / "pci-fixup.c"):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                if pc == fixup:
                    assert "void pci_fixup_device(uint32_t pass, pci_dev* dev)" in text, text
                    assert "schedule();" in text and not re.search(r"\breturn\s+[^;]", text), text
                else:
                    assert "return 7;" in text, text
                    if pc == caller:
                        assert re.search(r"pci_fixup_device\([^,;]+, [^;]+\);", text), text


def check_process_tick_calls(neverd, folder):
    """An optional IRQ-work call cannot define an argument to a void hook."""
    entry = 0x400
    for scheduler in ("scheduler_tick", "sched_tick"):
        hooks = ("account_process_tick", "hrtimer_run_queues", "raise_softirq",
                 "rcu_sched_clock_irq", "irq_work_tick", scheduler, "run_posix_cpu_timers")
        helpers = [(0x600 + 16 * i, name, (BTI, RET)) for i, name in enumerate(hooks)]
        # Keep the tick in W19. Current is SP_EL0; raise_softirq takes a
        # real number in W0 even after a call that has no result.
        words = [BTI, 0xA9BF7BF3, 0x2A0003F3, 0x2A0003E1, 0xD5384100]
        for (target, _, _), setup in zip(helpers, ((), (), (0x52800020,), (0x2A1303E0,),
                                                   (0x34000053,), (), ()), strict=True):
            words.extend(setup)
            words.append(branch(entry + 4 * len(words), target) | 1 << 31)
        words.extend((0xA8C17BF3, RET))
        bodies = [(entry, "update_process_times", words), *helpers]
        for opts, base in kernel_body_pairs(folder, "process-tick", bodies,
                                            symbol_prefixes=["T" + n for _, n, _ in bodies]):
            for text in kernel_sources(neverd, opts, base + entry, folder / "process-tick.c"):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                assert "void update_process_times(int32_t user_tick)" in text, text
                assert not re.search(r"\breturn\s+[^;]", text), text
                for name in ("hrtimer_run_queues", "irq_work_tick", scheduler, "run_posix_cpu_timers"):
                    assert f"{name}();" in text and f"= {name}(" not in text, text
                assert re.search(r"(?m)^ +account_process_tick\([^;]*, [^;]*user_tick", text), text
                assert re.search(r"(?m)^ +raise_softirq\([^;]*\b1[Uu]?\)*;", text), text
                assert re.search(r"(?m)^ +rcu_sched_clock_irq\([^;]*user_tick", text), text


def check_idle_and_reset_hooks(neverd, folder):
    """Preserve the checked CPU-idle index and EFI reset arguments."""
    entry, slow = 0x400, 0x580
    # Clang CFI/KCFI for void (*)(struct cpuidle_device *, int) and
    # efi_reset_system_t. Also cover normalized integer encodings.
    callbacks = []
    kinds = (("cpuidle_reflect", 0xEB7E177C4B9C52FE, 0x2BD0C57B, 0x4FC05F0C),
             ("efi_reboot", 0x2CFF39696A878806, 0x43DF15CE, 0xEEF97402))
    for name, slow_id, ordinary, normalized in kinds:
        idle = name == "cpuidle_reflect"
        for kind in ("slow", "kcfi", "normalized", "foreign"):
            # Load the hook through X8. The taken slow path must spill only
            # W1, not assume that all 64 bits of the index are defined.
            words = [BTI, 0xA9BD7BFD, 0xD538D088, 0xF9400108]
            if kind == "slow":
                words.extend((0xF100091F, 0x54000002 | (4 if idle else 7) << 5))  # cmp; b.hs
            if not idle:
                words.extend((0xAA1F03E1, 0xAA1F03E2, 0xAA1F03E3))
            if kind != "slow":
                type_id = {"kcfi": ordinary, "normalized": normalized,
                           "foreign": normalized ^ 1}[kind]
                words.extend((0xB85FC110, 0x72800011 | (type_id & 0xFFFF) << 5,
                              0x72A00011 | (type_id >> 16) << 5, 0x6B11021F,
                              0x54000040, 0xD4304500))
            site = entry + 4 * len(words)
            words.extend((0xD63F0100, 0xA8C37BFD, RET))
            if kind == "slow":
                # Only the device is 64 bits. The EFI mode lives in W0.
                words.extend((0xA90123E0, 0xB90023E1) if idle else
                             (0xB90013E0, 0xF9000FE8))
                for i in range(4):
                    part = slow_id >> (16 * i) & 0xFFFF
                    words.append((0xD2800000 if not i else 0xF2800000) | i << 21 | part << 5)
                words.append(0xAA0803E1)
                words.append(branch(entry + 4 * len(words), slow) | 1 << 31)
                words.extend((0xA94123E0, 0xB94023E1) if idle else
                             (0xB94013E0, 0xF9400FE8))
                words.append(branch(entry + 4 * len(words), site if idle else site - 12))
            if kind == "normalized":
                callbacks.append((entry if idle else slow, name, words))
            bodies = [(entry, name, words), (slow, "__cfi_slowpath", (BTI, RET))]
            for opts, base in kernel_body_pairs(folder, name + kind, bodies,
                                                symbol_prefixes=("T" + name,)):
                for text in kernel_sources(neverd, opts, base + entry, folder / "guarded.c"):
                    assert "void " + name + "(" in text, text
                    assert ("__cfi_slowpath(" if kind == "slow" else "brk #0x8228") in text, text
                    typed = re.search(r"(?m)^\s*__neverd_aarch64_raw_call\(\(\(void \(\*\)"
                                      r"\(([^)]*)\)[^;]+?\)\)\)\(([^;]+)\);", text)
                    assert bool(typed) == (kind != "foreign"), text
                    if typed:
                        assert "__builtin_trap" not in text and "no recovered" not in text, text
                        assert typed[1].count(",") == typed[2].count(",") == (1 if idle else 3), text
                        assert "int32_t" in typed[1], text

    # A BLR does not declare a function named "indirect". The two callbacks
    # have different signatures and are both live in the same translation unit.
    root = 0x300
    caller = (BTI, PUSH_LR, branch(root + 8, entry) | 1 << 31,
              0x52800020, 0xAA1F03E1, branch(root + 20, slow) | 1 << 31, POP_LR, RET)
    for opts, base in kernel_body_pairs(folder, "joint-hooks",
                                        [(root, "run_hooks", caller), *callbacks]):
        out = folder / "joint-hooks.c"
        # --callees writes a single HighC module. The individual exports
        # above also check both LLVMC pipelines.
        subprocess.run([neverd, "decompile", *opts, f"--func={base + root:#x}",
                        "--callees", "-o", str(out)], check=True)
        text = out.read_text()
        assert "bad source call" not in text and "__builtin_trap" not in text, text
        calls = re.findall(r"(?m)^ +__neverd_aarch64_raw_call\(\(\(void \(\*\)\(([^)]*)\)", text)
        assert sorted(c.count(",") for c in calls) == [1, 3], text


def check_irq_esr_hooks(neverd, folder):
    """Use the guard type, not the OS release, to select live register bytes."""
    entry, slow = 0x400, 0x580
    # Clang cross-DSO IDs (64 bits) and ordinary / normalized KCFI (32).
    # Both widths run on the same version and with the same register order.
    cases = (
        ("call_break_hook$" + "a1" * 16, 0xEF90B20DE0F853B9, ("*", "uint32_t")),
        ("call_break_hook", 0x987345C7, ("*", "uint64_t")),
        ("do_sysinstr", 0x73A3E14129CACBA3, ("uint32_t", "*")),
        ("do_sysinstr", 0xE06E2C4E, ("uint64_t", "*")),
        ("irq_chip_set_wake_parent", 0x566CDC1D6EC224D9, ("*", "uint32_t")),
        ("partition_irq_get_irqchip_state." + "bd" * 16, 0x70ACF9EF, ("*", "uint32_t", "*")),
        ("irq_chip_set_parent_state", 0x58E1238E0783DF2B, ("*", "uint32_t", "uint8_t")),
        # Passing a getter ID to a setter is not evidence for either prototype.
        ("irq_chip_set_parent_state", 0x6AE77D83, None),
    )
    for name, type_id, types in cases:
        # Load a callback without consuming the incoming argument registers.
        words = [BTI, 0xA9BD7BFD, 0xD538D088, 0xF9400108]
        cross_dso = type_id > 0xFFFFFFFF
        if cross_dso:
            words.extend((0xF100091F, 0x54000082))  # cmp x8,#2; b.hs slow
        else:
            words.extend((0xB85FC110, 0x72800011 | (type_id & 0xFFFF) << 5,
                          0x72A00011 | (type_id >> 16) << 5, 0x6B11021F,
                          0x54000040, 0xD4304500))
        site = entry + 4 * len(words)
        words.extend((0xD63F0100, 0xA8C37BFD, RET))
        if cross_dso:
            # Preserve X8 plus just the declared lanes around __cfi_slowpath.
            spills = [0xF9000BE8]
            for i, ty in enumerate(types):
                store = 0xF9000000 if ty == "*" else 0xB9000000
                spills.append(store | (3 + i) << (10 if ty == "*" else 11) | 31 << 5 | i)
            words.extend(spills)
            for i in range(4):
                part = type_id >> (16 * i) & 0xFFFF
                words.append((0xD2800000 if not i else 0xF2800000) | i << 21 | part << 5)
            words.append(0xAA0803E1)
            words.append(branch(entry + 4 * len(words), slow) | 1 << 31)
            words.extend(store | 1 << 22 for store in spills)
            words.append(branch(entry + 4 * len(words), site))
        bodies = [(entry, name, words), (slow, "__cfi_slowpath", (BTI, RET))]
        for opts, base in kernel_body_pairs(folder, f"dispatch-{type_id:x}", bodies,
                                            symbol_prefixes=("T" + name,)):
            for text in kernel_sources(neverd, opts, base + entry, folder / "dispatch.c"):
                assert ("__cfi_slowpath(" if cross_dso else "brk #0x8228") in text, text
                result = "void" if name == "do_sysinstr" else "int32_t"
                call = re.search(r"__neverd_aarch64_raw_call\(\(\(" + result +
                                 r" \(\*\)\(([^)]*)\)", text)
                assert bool(call) == bool(types), text
                if types:
                    args = call[1].split(", ")
                    assert len(args) == len(types) and all(
                        ty in arg for ty, arg in zip(types, args)), text
                    assert "__builtin_trap" not in text and "no recovered" not in text, text


def check_pci_fixup_hook(neverd, folder):
    # Clang's cross-DSO, KCFI and normalized KCFI signatures for
    # void (*)(struct pci_dev *). A different ID must not type the BLR.
    entry, slowpath = 0x400, 0x580
    for kind in ("kcfi", "normalized", "foreign", "slow"):
        body = [BTI, 0xA9BE7BFD, 0xF9400028]  # ldr x8,[x1]
        if kind == "slow":
            # Preserve the incoming device and target over the slow call.
            body += [0x350000A0, 0xAA0103E0, 0xD63F0100, 0xA8C27BFD, RET,
                     0xA90123E1]
            for i, imm in enumerate((0xA4C7, 0x60C5, 0xFD65, 0x838F)):
                body.append((0xD2800000 if i == 0 else 0xF2800000) | i << 21 | imm << 5)
            body += [0xAA0803E1, branch(entry + 56, slowpath) | 1 << 31,
                     0xA94123E1, branch(entry + 64, entry + 16)]
        else:
            type_id = {"kcfi": 0x3BCCD5AD, "normalized": 0xB24C9D29,
                       "foreign": 0xB24C9D28}[kind]
            body += [0xAA0103E0, 0xB85FC110, 0x72800011 | (type_id & 0xFFFF) << 5,
                     0x72A00011 | (type_id >> 16) << 5, 0x6B11021F, 0x54000040,
                     0xD4304500, 0xD63F0100, 0xA8C27BFD, RET]
        bodies = [(entry, "pci_fixup_device", body),
                  (slowpath, "__cfi_slowpath", (BTI, RET))]
        for opts, base in kernel_body_pairs(
                folder, "pci-hook-" + kind, bodies, symbol_prefixes=("Tpci_fixup_",)):
            for text in kernel_sources(neverd, opts, base + entry, folder / "pci-hook.c"):
                # LLVM represents the callback's pointer parameter as opaque.
                # Check the actual BLR cast and one argument, not a prototype.
                typed = re.search(r"(?m)^\s*__neverd_aarch64_raw_call\(\(\(void \(\*\)"
                                  r"\((?:(?:struct )?pci_dev|void)\s*\*\)[^;]+?\)\)\)\(([^,;]+)\);",
                                  text)
                assert bool(typed) == (kind != "foreign"), text
                assert ("__cfi_slowpath(" if kind == "slow" else "brk #0x8228") in text, text
                if typed:
                    assert "dev" in typed[1] or re.search(r"\b\w+ = [^;]*\bdev;", text), text
                    assert "__builtin_trap" not in text and "no recovered" not in text, text


def check_pci_fixup_bounds(neverd, folder):
    # The table contains PREL32 words. Copying arbitrary bytes around
    # either bound to distinct C arrays breaks both the walk and the hooks.
    start, entry, lo = 0x1800, 0x400, 0x14D0
    hi = lo + 0x30
    body = (BTI, 0xB0000008, 0x91000109 | (hi & 4095) << 10,
            0x91000108 | (lo & 4095) << 10, 0xA9002408, RET)
    begin, end = "__start_pci_fixups_header", "__end_pci_fixups_header"
    for complete in (True, False):
        bounds = [(lo, begin), (hi, end if complete else end + "_extra")]
        data = make_image(start, extra_symbols=[(entry, "Tget_bounds")] +
                          [(pc, "R" + name) for pc, name in bounds],
                          symbol_prefixes=("R__start_pci_", "R__end_pci_"))
        struct.pack_into(f"<{len(body)}I", data, entry, *body)
        symbols = [("get_bounds", 0x12, 1, entry, 4 * len(body))]
        symbols.extend((name, 0x10, 1, pc, 0) for pc, name in bounds)
        for elf, base in ((False, 0x640000), (True, 0x850000)):
            path = folder / ("bounds.elf" if elf else "bounds.Image")
            path.write_bytes(linked_elf(data, start, base, extra_symbols=symbols) if elf else data)
            opts = [str(path)]
            if not elf:
                opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
            for mode, text in enumerate(kernel_sources(
                    neverd, opts, base + entry, folder / "bounds.c")):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                if mode == 0:
                    function = text.split("/* neverd.entry:")[-1]
                    for marker in (begin, end):
                        assert bool(re.search(rf"{marker}\b", function)) == complete, text
                elif complete:
                    assert "original loaded image storage" in text, text
                    assert all(f"0x{pc:X}" in text for pc, _ in bounds), text


def check_sparse_init_calls(neverd, folder):
    # On one edge X0 has been clobbered by a void call, on the other
    # it's the original nid. Neither is an input of the buffer cleanup.
    init, nid, fini, free, other = 0x400, 0x480, 0x500, 0x580, 0x600
    setup, alloc = 0x700, 0x780

    def invoke(site, target):
        return branch(site, target) | (1 << 31)

    bodies = [
        (init, "sparse_init", (
            BTI, PUSH_LR, 0x52800020, 0xD2800041, 0xD2800102, 0xD28000C3,
            invoke(init + 24, nid), POP_LR, RET)),
        (nid, "sparse_init_nid", (
            BTI, PUSH_LR, 0xEB02003F, 0x54000042,  # cmp x1,x2; b.hs cleanup
            invoke(nid + 16, other), invoke(nid + 20, fini), POP_LR, RET)),
        (fini, "sparse_buffer_fini", (
            BTI, PUSH_LR, 0xD2800800, invoke(fini + 12, free), POP_LR, RET)),
        (free, "sparse_buffer_free", (BTI, 0x528000E0, RET)),
        (other, "schedule", (BTI, 0x528000E0, RET)),
        (0x680, "sparse_buffer_fini_extra", (BTI, 0x528000E0, RET)),
        (setup, "sparse_buffer_init", (BTI, 0x528000E0, RET)),
        (alloc, "sparse_buffer_alloc", (BTI, 0x91002000, RET)),  # add x0,x0,#8
    ]
    for opts, base in kernel_body_pairs(
            folder, "sparse-init", bodies, symbol_prefixes=("Tsparse_", "buffer_f")):
        for pc, name, _ in bodies:
            if pc == other:
                continue
            for text in kernel_sources(neverd, opts, base + pc, folder / "sparse.c"):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                if pc == alloc:
                    assert "void* sparse_buffer_alloc(uint64_t size)" in text, text
                    assert re.search(r"\breturn\s+[^;]", text), text
                    continue
                if name.endswith("_extra"):
                    assert "return 7;" in text, text
                    continue
                assert f"void {name}(" in text and not re.search(r"\breturn\s+[^;]", text), text
                calls = re.sub(r"\((?:int32_t|uint64_t)\)", "", text)
                calls = re.sub(r"(?<!\w)\((0x[0-9A-F]+|[0-9]+)\)", r"\1", calls)
                if pc == init:
                    assert "sparse_init_nid(1, 2, 8, 6);" in calls, text
                elif pc == nid:
                    assert ("int32_t nid, uint64_t pnum_begin, uint64_t pnum_end, "
                            "uint64_t map_count") in text, text
                    assert "schedule();" in text and "sparse_buffer_fini();" in text, text
                elif pc == fini:
                    assert re.search(r"void sparse_buffer_fini\((?:void)?\) \{", text), text
                    assert re.search(r"sparse_buffer_free\((?:64|0x40)\);", calls), text
                elif pc == setup:
                    assert "void sparse_buffer_init(uint64_t size, int32_t nid)" in text, text
                else:
                    assert "void sparse_buffer_free(uint64_t size)" in text, text


def check_internal_kernel_arity(neverd, folder):
    # A library has two-argument APIs with these names. In this linked
    # kernel the callees take current, who and a pointer into the caller
    # frame. Only getrusage has an explicit kernel ABI; the other local
    # name exercises the measured (untyped) inputs.
    caller, callee = 0x480, 0x600
    bodies = []
    for offset, name in ((0, "getrusage"), (0x200, "getrlimit")):
        bodies.extend([
            (caller + offset, "read_" + name, (
                BTI, 0xA9BE7BFD, 0x528000A1, 0x910043E2,  # save LR; w1=5; x2=&slot
                branch(caller + 16, callee) | 1 << 31,
                0xF9400BE0, 0xA8C27BFD, RET)),  # return slot
            (callee + offset, name, (BTI, 0x8B214008, 0xF9000048, RET)),
        ])
    for opts, base in kernel_body_pairs(folder, "kernel-arity", bodies):
        for entry, _, _ in bodies[::2]:
            for text in kernel_sources(neverd, opts, base + entry, folder / "arity.c"):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                if entry == caller:
                    assert re.search(r"void getrusage\w*\(task_struct\*, int32_t, rusage\*\)", text), text
                call = re.search(r"(?m)^ [^;\n]*\b(?:getrusage\w*|getrlimit\w*|sub_\w+)\(([^;]*)\);", text)
                assert call and call[1].count(",") == 2, text
                assert "&" in call[1].rsplit(",", 1)[1], text


def check_log_cleanup_arguments(neverd, folder):
    """A logging call cannot supply a value to the next function."""
    use, release, log = 0x480, 0x5A0, 0x620
    for case in ("unused", "required", "supplied", "integer"):
        logger = "printk" if case == "integer" else "_dev_err"
        # Preserve a device pointer across a call. Fall through with
        # whatever remains in x0, or supply the HBA explicitly.
        body = (BTI, PUSH_LR, 0xA9BF53F3, 0xAA0203F3,  # save x19/x20; x19=x2
                branch(use + 16, log) | 1 << 31,
                0xD2800AA0 if case == "supplied" else NOP,  # mov x0,#85
                0xAA1303E1, branch(use + 28, release) | 1 << 31,
                0xA8C153F3, 0x52800000, POP_LR, RET)
        # Device->hostdata is set to NULL. The negative case reads HBA.
        store = 0xF9000020 if case == "required" else 0xF900003F
        bodies = [(use, "release_after_log", body),
                  (release, "ufshpb_destroy_lu", (BTI, store, RET)),
                  (log, logger, (BTI, 0x528000E0, RET))]
        for opts, base in kernel_body_pairs(folder, "device-release-" + case, bodies,
                                            symbol_prefixes=("Tufshpb_", "T_dev_")):
            for text in kernel_sources(neverd, opts, base + use, folder / "release.c"):
                assert "void ufshpb_destroy_lu(ufs_hba*, scsi_device*);" in text, text
                assert not re.search(r"=\s*_dev_err\(", text), text
                call = re.search(r"^ +ufshpb_destroy_lu\((.+)\);", text, re.MULTILINE)
                assert call, text
                first, device = call[1].rsplit(", ", 1)
                assert "arg2" in device, text
                if case == "required":
                    assert "__builtin_trap" in text, text
                    continue
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                if case == "unused":
                    assert re.search(r"\b(?:0|NULL)\b", first), text
                if case == "supplied":
                    assert re.search(r"\b(?:85|0x55)\b", first), text
                if case == "integer":
                    assert "printk(" in text and not re.search(r"\b(?:0|NULL)\b", first), text


def check_move_wide_inputs(neverd, folder):
    # MOVK reads a partial old value. The second half of a KCFI type ID
    # can make that dependence dead. Neither half alone suffices, and an
    # intervening store or an exit can still observe the old bits.
    lo, hi = 0x72824680, 0x72AACF00  # MOVK W0,#0x1234 and #0x5678,LSL #16
    xlo, xhi = lo | 1 << 31, hi | 1 << 31
    top = [xhi | 1 << 22, xlo | 1 << 22]
    cases = [
        ("forward", [lo, hi], 0),
        ("reverse", [hi, lo], 0),
        ("wide", [*top, xlo, xhi], 0),
        ("hole", [*top, xlo], 1),
        ("repeat", [lo, lo], 1),
        ("store", [lo, 0xB9000020, hi], 2),  # STR W0,[X1]
        ("exit", [lo, 0xB5000041, hi], 2),   # CBNZ X1,RET
    ]
    bodies = [(0x800 + i * 0x40, "write_" + name, [BTI, *code, RET])
              for i, (name, code, _) in enumerate(cases)]
    for opts, base in kernel_body_pairs(folder, "move-wide", bodies):
        for (entry, name, _), (_, _, count) in zip(bodies, cases):
            for text in kernel_sources(neverd, opts, base + entry, folder / "move-wide.c"):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                signature = re.search(r"(?m)^u?int(?:32|64)_t \w+\(([^()]*)\) \{", text)
                assert signature and len(re.findall(r"\barg\d+\b", signature[1])) == count, (name, text)
                if not count:
                    assert re.search(r"0x56781234|0x1234\b", text, re.I), (name, text)


def check_cfi_breaks(neverd, folder):
    # A WARN handler reads the encoded X target and W type and resumes at
    # the same call (or tail branch) as the successful check. An ordinary
    # BRK merely sharing those immediate bits must not gain this contract.
    entry = 0x900
    for name, target, tail, valid in (("indirect", 8, False, True),
                                       ("tail", 16, True, True),
                                       ("other", 8, False, False)):
        scratch = 9 if target == 16 else 16
        type_reg = 17
        code = 0x8000 | type_reg << 5 | (target if valid else target + 1)
        body = [] if tail else [PUSH_LR]
        body += [
            0xAA0003E0 | target, 0xD28000A0,  # target = x0; x0 = 5
            0xB85FC000 | target << 5 | scratch,  # ldur Wscratch, [Xtarget, #-4]
            0x52800000 | 0x124B << 5 | type_reg,
            0x72A00000 | 0xABA4 << 5 | type_reg,
            0x6B00001F | type_reg << 16 | scratch << 5,
            0x54000040, 0xD4200000 | code << 5,  # b.eq +8; brk
            (0xD61F0000 if tail else 0xD63F0000) | target << 5,
        ]
        if not tail:
            body += [POP_LR, RET]
        bodies = [(entry, "checked_invoke", body)]
        for opts, base in kernel_body_pairs(folder, "cfi-" + name, bodies, version="6.6.0"):
            for text in kernel_sources(neverd, opts, base + entry, folder / "cfi.c"):
                assert "__builtin_trap(" not in text, text
                assert text.count(f'"brk #{code:#x}"') == 1, text
                if not valid:
                    assert "__builtin_unreachable()" in text, text
                    assert f'__asm__("x{type_reg}")' not in text, text
                    continue
                assert "__builtin_unreachable()" not in text, text
                for reg in (target, type_reg):
                    assert f'__asm__("x{reg}")' in text, text
                assert re.search(r'brk #0x\w+"\s*:\s*:\s*"r"\(\w+\), "r"\(\w+\)\s*:\s*"memory"', text), text


def check_cfi_restored_argument(neverd, folder):
    # Propagation rewrites a real MOV X0,Xsaved after the helper to X0=X0.
    # A saved pointer used only to fetch ops->method is not argument setup.
    helper = 0x780
    bodies = [(helper, "schedule", [BTI, 0xD280A220, RET])]
    cases = ("restored", "early", "base", "empty", "self",
             "low", "high", "arm_only", "load_base")
    forwarded = {"restored", "early", "low", "high"}
    for i, kind in enumerate(cases):
        entry, saved = 0x800 + 0x80 * i, 19 + i
        body = [BTI, 0xA9BF7BE0 | saved, 0xAA0003E0 | saved,
                branch(entry + 12, helper) | 0x80000000]
        restore = 0xAA0003E0 | saved << 16
        if kind in ("base", "early", "load_base"):
            body.append(restore)
        # A restore used only as the method-load base still isn't an
        # argument when the conditional scratch assignment precedes the load.
        if kind == "load_base":
            body += [0xB5000040 | saved, 0x52802491]  # cbnz Xsaved; mov w17, #0x124
        base_reg = 0 if kind in ("base", "load_base") else saved
        body += [0xF9400808 | base_reg << 5, 0xF9400508]
        if kind in ("restored", "low", "high"):
            body.append(restore)
        if kind == "self":
            body.append(0xAA0003E0)
        if kind in ("low", "high", "arm_only"):
            body += [0xB5000048, restore if kind == "arm_only" else 0x52802491]
        # Both MOVKs together overwrite the scratch word, in either order.
        hash_words = [0x52800011 | 0x124B << 5, 0x72A00011 | 0xABA4 << 5]
        if kind in ("low", "high", "load_base"):
            hash_words[0] |= 0x20000000
        if kind == "high":
            hash_words.reverse()
        body += [
            0xB85FC110, *hash_words,
            0x6B11021F, 0x54000040, 0xD4200000 | 0x8228 << 5, 0xD63F0100,
            0x528000E0, 0xA8C17BE0 | saved, RET,
        ]
        bodies.append((entry, "checked_" + kind, body))

    for opts, base in kernel_body_pairs(folder, "cfi-restore", bodies, version="6.6.0"):
        for (entry, _, _), kind in zip(bodies[1:], cases):
            for text in kernel_sources(neverd, opts, base + entry, folder / "restore.c"):
                assert "__builtin_trap(" not in text, text
                assert text.count('"brk #0x8228"') == 1, text
                calls = [s for s in text.splitlines() if "__neverd_aarch64_raw_call(" in s
                         and not s.startswith("#")]
                assert len(calls) == 1, text
                assert calls[0].endswith("();") == (kind not in forwarded), text


def check_pmu_callbacks(neverd, folder):
    # free_pmuirq(unsigned irq, int cpu, void *devid). An untyped BLR
    # observes X0 and X1 conservatively; those are not 64-bit inputs to
    # armpmu_free_irq. Exercise the checked fast edge and a spill/reload.
    entry, slowpath = 0x500, 0x680
    devid = 0x1A60
    for kind in ("slow", "kcfi", "normalized", "foreign"):
        body = [BTI, 0xA9BE7BFD, 0x0B010008, 0xD538D088, 0xF9400108]
        if kind == "slow":
            invoke, slow = entry + 24, entry + 40
            body += [cbz_w1(entry + 20, slow), 0xAA1F03E2, 0xD63F0100, 0xA8C27BFD, RET,
                     0x290207E0, 0xF9000FE8]  # stp w0,w1,[sp,#16]; str x8,[sp,#24]
            for i, imm in enumerate((0xC636, 0x396D, 0x137E, 0x1A9D)):
                body.append((0xD2800000 if i == 0 else 0xF2800000) | i << 21 | imm << 5)
            body += [0xAA0803E1, branch(slow + 28, slowpath) | 1 << 31,
                     0xF9400FE8, 0x294207E0, branch(slow + 40, invoke)]
        else:
            # Clang's plain and normalized KCFI type records. Only the
            # exact signature justifies the narrow callback declaration.
            type_id = {"kcfi": 0xABA4124B, "normalized": 0x500DB3B9,
                       "foreign": 0x500DB3B8}[kind]
            # Keep the address of the writable slot, not its contents or
            # the address it once had at link time. ADRP X2; ADD X2,X2,#lo12.
            body += [0xB0000002, 0x91000042 | (devid & 4095) << 10, 0xB85FC110,
                     0x72800011 | (type_id & 0xFFFF) << 5,
                     0x72A00011 | (type_id >> 16) << 5,
                     0x6B11021F, 0x54000040, 0xD4304500, 0xD63F0100, 0xA8C27BFD, RET]
        bodies = [(entry, "armpmu_free_irq", body),
                  (slowpath, "__cfi_slowpath", (BTI, RET))]
        data = [(devid, "dcpu_bank"), (devid + 8, "dafter_bank")]
        for opts, base in kernel_body_pairs(folder, "pmu-" + kind, bodies, data_symbols=data):
            for i, text in enumerate(kernel_sources(neverd, opts, base + entry, folder / "pmu.c")):
                assert "void armpmu_free_irq(int32_t irq, int32_t cpu)" in text, text
                typed = re.search(r"\(\*\)\(uint32_t,\s*int32_t,\s*void\s*\*\)", text)
                assert bool(typed) == (kind != "foreign"), text
                if kind == "slow":
                    assert "__cfi_slowpath(" in text, text
                else:
                    assert "brk #0x8228" in text, text
                if typed:
                    assert "__builtin_trap" not in text and "no recovered" not in text, text
                    if kind != "slow" and "--loader=binary" in opts:
                        if i == 0:
                            assert f"&g_{base + devid:X}_bytes[0]" in text, text
                        else:
                            assert "original loaded image storage" in text, text
                            assert f"0x{devid:X}ULL" in text, text


def check_kernel_optional_inputs(neverd, folder):
    # The same release can contain a backported CPU argument or a separate
    # PMU bank. Check the incoming values, not the banner. A use after BL
    # is not evidence of an entry pointer.
    for changed in (False, True):
        bank = ((0x34000062, 0xB9000001, 0xB9000402) if changed else
                (0x34000061, 0x0B010008, NOP))  # cbz w2/w1; consume args
        cpu = (0x34000040, 0x528000E0) if changed else (0x528000E0,)
        neon = (0xB4000040, 0xF900001F) if changed else (0x528000E0,)
        bodies = [
            (0x480, "armpmu_free_irq", (BTI, *bank, RET)),
            (0x500, "invalidate_bh_lrus_cpu", (BTI, *cpu, RET)),
            (0x580, "ipi_setup", (BTI, *cpu, RET)),
            (0x600, "kernel_neon_begin", (BTI, *neon, RET)),
            (0x680, "kernel_neon_end",
             (BTI, PUSH_LR, branch(0x688, 0x780) | 1 << 31, 0xF9400000, POP_LR, RET)),
            (0x700, "armpmu_free_irq_extra", (BTI, 0x528000E0, RET)),
            (0x740, "__do_trace_android_vh_jiffies_update", (BTI, *neon, RET)),
            (0x780, "untyped_provider", (BTI, 0x528000E0, RET)),
        ]
        for opts, base in kernel_body_pairs(
                folder, f"optional-cpu-{changed}", bodies, version="6.12.0",
                symbol_prefixes=("Tkernel_neon_", "Tarmpmu_free_", "Tipi_set",
                                 "Tinvalidate_bh_lrus_")):
            for pc, name, _ in bodies[:-1]:
                for text in kernel_sources(neverd, opts, base + pc, folder / "optional.c"):
                    if name.endswith("_extra"):
                        assert "return 7;" in text, text
                        continue
                    if name == "kernel_neon_end":
                        assert not re.search(r"^void kernel_neon_end\([^)]*\*", text, re.M), text
                        continue
                    assert "__builtin_trap" not in text and "no recovered" not in text, text
                    decl = re.search(rf"^void {name}\(([^)]*)\) \{{", text, re.M)
                    assert decl and not re.search(r"\breturn\s+[^;]", text), text
                    args = [] if decl[1] in ("", "void") else decl[1].split(", ")
                    if name == "armpmu_free_irq":
                        assert args[-2:] == ["int32_t irq", "int32_t cpu"], text
                        assert len(args) == (3 if changed else 2), text
                        if changed:
                            assert "*" in args[0], text
                    elif (name == "kernel_neon_begin" or name.startswith("__do_trace_")) and changed:
                        assert len(args) == 1 and "*" in args[0], text
                    else:
                        assert args == (["int32_t cpu"] if changed else []), text


def check_tick_hook_inputs(neverd, folder):
    """A specialized trace wrapper supplies its own NULL hook payload."""
    caller, hook, iterator = 0x400, 0x500, 0x580
    name = "__do_trace_android_vh_tick_nohz_idle_stop_tick"
    helpers = ("mlock_drain_local", "__migrate_enable", "migrate_disable")
    code = [BTI, PUSH_LR, 0xD538D088, 0xB4000048]  # mrs x8,tpidr_el1; cbz x8,+8
    callees = [(hook, name, (BTI, PUSH_LR, 0xAA1F03E0, 0xAA1F03E1,
                            branch(hook + 16, iterator) | 1 << 31, POP_LR, RET))]
    callees += [(0x600 + i * 0x40, fn, (BTI, 0x528000E0, RET))
                for i, fn in enumerate(helpers)]
    for target, _, _ in callees:
        code.append(branch(caller + 4 * len(code), target) | 1 << 31)
    code.extend((POP_LR, RET))
    bodies = [(caller, "tick_nohz_idle_stop_tick", code), callees[0],
              (iterator, "consume_hook", (BTI, 0xB4000040, 0xF9000001, RET)), *callees[1:]]
    for opts, base in kernel_body_pairs(
            folder, "tick_hook", bodies, version="6.18.0",
            symbol_prefixes=("Tmlock_", "Tmigrate_", "T__do_trace_")):
        for text in kernel_sources(neverd, opts, base + caller, folder / "tick-hook.c"):
            body = text.split(") {", 1)[1]
            assert "arg0" not in body and "__builtin_trap" not in body, text
            for _, target, _ in callees:
                assert re.search(rf"(?m)^ +{target}\(\);", body), text


def check_warning_results(neverd, folder):
    # Each return can keep x0 from the entry or leave it from the logger.
    # Only the first variant gets a confirmed void warning on every call.
    warn, printk, table = 0xA00, 0xA40, 0x900
    labels = [(warn, "T__warn_printk"), (printk, "Tprintk"),
              (table, "D__start___bug_table")]
    cases = ("discarded", "assigned", "read", "print", "ordinary", "different")
    functions = []
    sites = []
    for i, name in enumerate(cases):
        target = 0x400 + i * 0x80
        labels.append((target, "Twarn_" + name))
        log = printk if name == "print" else warn
        after = {"assigned": [0x528000E0], "read": [0x11000400]}.get(name, [])
        before = [NOP] if name == "different" else []
        site = target + 20 + len(before) * 4
        if name != "ordinary":
            sites.append(site)
        # cbz x0, epilogue ; mov w0, #1 ; bl <log> ; brk #0x800
        guard = 0xB4000000 | ((4 + len(before) + len(after)) << 5)
        body = [BTI, PUSH_LR, guard, 0x52800020, branch(target + 16, log) | 1 << 31,
                *before, NOP if name == "ordinary" else 0xD4210000, *after, POP_LR, RET]
        functions.append((target, body))
    labels.append((table + len(sites) * 8, "D__stop___bug_table"))
    data = make_image(0x1000, version="5.10.209-android12-9-fixture",
                      modern_kallsyms=True, extra_symbols=sorted(labels),
                      symbol_prefixes=("Twarn_", "T__warn_"))
    for address, code in functions:
        struct.pack_into(f"<{len(code)}I", data, address, *code)
    for address in (warn, printk):
        struct.pack_into("<3I", data, address, BTI, 0x52800120, RET)
    for i, site in enumerate(sites):
        row = table + i * 8
        struct.pack_into("<iH", data, row, site - row, 1)
    for efi, base in ((False, 0x540000), (True, 0)):
        path = folder / ("warn.efi" if efi else "warn.Image")
        path.write_bytes(with_efi_stub(data) if efi else data)
        args = [neverd, "fast-decompile", str(path), "--no-debug"]
        if not efi:
            args.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        for i, name in enumerate(cases):
            pc = base + 0x400 + i * 0x80
            out = folder / f"warn-{name}-{base:x}.c"
            subprocess.run([*args, f"--func={pc:#x}", "-o", str(out)], check=True)
            src = out.read_text()
            if name == "discarded":
                assert "void warn_discarded(uint64_t x0)" in src, src
                assert "__warn_printk(1);" in src and "brk #0x800" in src, src
                assert not re.search(r"\breturn\s+[^;]+;", src), src
            else:
                assert re.search(rf"\buint(?:32|64)_t warn_{name}\(uint64_t x0\)", src), src
                assert "return x0;" in src, src
                if name == "assigned":
                    assert "return 7;" in src, src
        whole = folder / f"warnings-{base:x}.c"
        subprocess.run([*args, "-o", str(whole)], check=True)
        text = whole.read_text()
        assert "void warn_discarded(uint64_t x0)" in text, text
        for name in ("assigned", "read"):
            assert re.search(rf"\buint(?:32|64)_t warn_{name}\(", text), text


def check_optional_callback_results(neverd, folder):
    # A non-tail call on one path, an untouched x0 on the other.
    indirect = (BTI, PUSH_LR, 0xB4000041, 0xD63F0020, POP_LR, RET)
    cases = [
        ("Tdiscarded_callback", indirect),
        ("Tobserved_callback", indirect),
        ("tprivate_callback", indirect),
        ("Wweak_callback", indirect),
        ("Tshared_callback", indirect),
        ("Tassigned_callback", (BTI, PUSH_LR, 0xB4000061, 0xD63F0020,
                                0x14000002, 0x528000E0, POP_LR, RET)),
        ("Ttail_callback", (BTI, 0xB4000041, 0xD61F0020, RET)),
        ("Tuncalled_callback", indirect),
    ]
    symbols = [(0x600, "Tother_callback")]
    functions = []
    for i, (name, body) in enumerate(cases):
        target = 0x400 + i * 0x80
        symbols.append((target, name))
        functions.append((target, body))
        if name == "Tuncalled_callback":
            continue
        caller = target + 0x40
        symbols.append((caller, "Tinvoke_" + name[1:]))
        # Only one caller uses w0. The rest replace the result.
        consume = 0x11000400 if name == "Tobserved_callback" else 0x52800220
        functions.append((caller, (BTI, PUSH_LR, branch(caller + 8, target) | 1 << 31,
                                   consume, POP_LR, RET)))
    data = make_image(0x1800, version="5.10.209-android12-9-fixture",
                      extra_symbols=sorted(symbols),
                      symbol_prefixes=("Tinvoke_", "callback", "Tdiscarded_", "Tobserved_"))
    for address, code in functions:
        struct.pack_into(f"<{len(code)}I", data, address, *code)

    for efi, base in ((False, 0x540000), (True, 0)):
        path = folder / ("callback.efi" if efi else "callback.Image")
        path.write_bytes(with_efi_stub(data) if efi else data)
        opts = [str(path)]
        if not efi:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        output = folder / "callbacks.c"
        subprocess.run([neverd, "fast-decompile", *opts, "--no-debug", "-o", str(output)],
                       check=True)
        text = output.read_text()
        for i, (name, _) in enumerate(cases):
            pc = base + 0x400 + i * 0x80
            match = re.search(rf"(?m)^// {pc:#x}\n([^(\n]+)\(", text)
            assert match, name
            result = match[1].split()[0]
            if name == "Tdiscarded_callback":
                assert result == "void", match[0]
            else:
                assert result in ("uint32_t", "uint64_t"), match[0]


def check_split_void_exits(neverd, folder):
    # The fast exit leaves X0 alone; the other path leaves an unrelated
    # word. Neither path returns an integer to the caller.
    params = {
        "__audit_syscall_exit": ["int32_t", "int64_t"],
        "__audit_syscall_entry": ["int32_t", *["uint64_t"] * 4],
        "__audit_uring_exit": ["int32_t", "int64_t"],
        "ktime_get_ts64": ["*"],
        "ktime_get_raw_ts64": ["*"],
        "ktime_get_real_ts64": ["*"],
        "ktime_get_coarse_ts64": ["*"],
        "ktime_get_coarse_real_ts64": ["*"],
        "ktime_get_coarse_real_ts64_mg": ["*"],
        "ktime_get_real_ts64_mg": ["*"],
        "ktime_get_clock_ts64": ["int32_t", "*"],
        "collect_signal": ["int32_t", "*", "*", "*"],
        "add_sit_entry": ["uint32_t", "*"],
        "arch_timer_check_ool_workaround": ["uint32_t", "*"],
        "check_usemap_section_nr": ["int32_t", "*"],
        "set_smp_ipi_range": ["int32_t", "int32_t"],
    }
    lookalikes = ("add_sit_entry_extra", "ktime_get_aux_ts64", "__audit_uring_exit.clone")
    bodies = [(0x400 + i * 0x40, name, (BTI, 0x34000040, 0x528000E0, RET))
              for i, name in enumerate(params)]
    for name in lookalikes:
        bodies.append((0x400 + len(bodies) * 0x40, name, (BTI, 0x528000E0, RET)))
    for opts, base in kernel_body_pairs(
            folder, "split-void", bodies,
            symbol_prefixes=tuple("T" + name[:-1] for name in params)):
        for pc, name, _ in bodies:
            for text in kernel_sources(neverd, opts, base + pc, folder / "split-void.c"):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                if name in lookalikes:
                    assert "return 7;" in text, text
                    continue
                decl = re.search(rf"^void {name}\(([^)]*)\) \{{", text, re.M)
                assert decl and not re.search(r"\breturn\s+[^;]", text), text
                types = [p.rsplit(" ", 1)[0] for p in decl[1].split(", ")]
                assert ["*" if t.endswith("*") else t for t in types] == params[name], text
                if "struct sigpending*" in decl[1]:
                    assert "struct sigpending;" in text[:decl.start()], text
                    assert "typedef struct sigpending sigpending;" not in text, text


def check_overlapping_pair_stores(neverd, folder):
    # Preserve the writes, not just the final bytes. Clang otherwise removes
    # the zero and restore of the two middle words as a no-op at -O2.
    bodies = [
        (0x500, "reset_preserving_fields",
         (BTI, 0xA9408C02, 0xA9007C1F, 0xA900FC02, 0xA9017C03, RET)),
        # Same displacements on opposite sides of an update to the base.
        (0x600, "reset_disjoint_fields",
         (BTI, 0xA9007C1F, 0x91008000, 0xA900FC02, RET)),
        # A dynamic offset from the Image base is not a direct global.
        (0x700, "reset_indexed_fields",
         (BTI, 0x90000001, 0x8B000020, 0xA9408C02, 0xA9007C1F, 0xA900FC02,
          0xA9017C03, RET)),
    ]
    for opts, base in kernel_body_pairs(folder, "pair-stores", bodies):
        for pc, name, _ in bodies:
            for text in kernel_sources(neverd, opts, base + pc, folder / "pair-stores.c"):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                accesses = [line for line in text.splitlines()
                            if "volatile" in line and "*" in line and "=" in line]
                assert len(accesses) == (0 if name == "reset_disjoint_fields" else 4), text


def check_conditional_counter_write(neverd, folder):
    # The zero-amount edge still reads and writes the counter. A different
    # field, or a nonzero constant on that edge, is not such an update.
    bodies = [
        (entry, name, (
            BTI, 0xB4000061, 0xF9400023, 0x14000002,  # x3 = x1 ? *x1 :
            fallback, 0xF9401408, 0x8B030108,  # fallback; x8 = [x0+40] + x3
            store, 0xAA0303E0, RET))
        for entry, name, fallback, store in (
            (0x500, "add_or_zero", 0xD2800003, 0xF9001408),
            (0x600, "add_or_one", 0xD2800023, 0xF9001408),
            (0x700, "copy_elsewhere", 0xD2800003, 0xF9001808),
        )
    ]
    for opts, base in kernel_body_pairs(folder, "counter", bodies):
        for pc, name, _ in bodies:
            for text in kernel_sources(neverd, opts, base + pc, folder / "counter.c"):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                accesses = sum(line.count("volatile") for line in text.splitlines()
                               if "*" in line and "=" in line)
                assert accesses == (2 if name == "add_or_zero" else 0), text


def check_widened_store(neverd, folder):
    """A small immediate copied into Xn must not shrink a later STP to a word."""
    entry = 0x540
    bodies = [(entry, "store_limits", (
        BTI, 0xB2407BEB, 0xF2C0004B,  # mov x11,#0x7fffffff; movk x11,#2,lsl #32
        0xA9007C0B, RET))]  # stp x11,xzr,[x0]
    for opts, base in kernel_body_pairs(folder, "wide-store", bodies):
        for text in kernel_sources(neverd, opts, base + entry, folder / "limits.c"):
            assert "__builtin_trap" not in text and "no recovered" not in text, text
            writes = [line for line in text.splitlines() if line.strip().startswith("*(")]
            assert len(writes) == 2 and all("int64_t" in line for line in writes), text
            assert "0x27FFFFFFF" in text or "0x200000000" in text, text


def check_cfi_linker_extent(neverd, folder):
    # The linker-generated check is followed by an unnamed PACIASP; BRK #1
    # stub. Its ABI must not turn the next kallsyms name into an exact end.
    base, check = 0x641000, 0x600
    stub, fail = check + 16, check + 24
    data = make_image(0x1800, extra_symbols=[(check, "T__cfi_check"),
                                             (fail, "T__cfi_check_fail")])
    struct.pack_into("<8I", data, check, BTI, 0xB4000040, NOP, RET,  # cbz x0,ret
                     PACIASP, 0xD4200020, BTI, RET)
    path = folder / "cfi-linker.Image"
    path.write_bytes(data)
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
    sizes = {int(r["addr"], 16) - base: r["size"] for r in rows}
    assert sizes[check] <= stub - check and stub in sizes and fail in sizes, sizes


def check_conditional_word_write(neverd, folder):
    # The early exits return the incoming X0, even though the only use
    # in the arithmetic arm reads W0. One exit signs and authenticates LR.
    guarded = (BTI, 0x4A030048, 0x37000108,  # eor w8,w2,w3; tbnz w8,#0,ret
               PACIASP, 0x39400028, AUTIASP, 0x36000088,  # ldrb; tbz w8,#0,ret
               0x531E7408, 0x121C0108, 0x2A000100, RET)  # lsl; and; orr w0,w8,w0
    update = (BTI, 0x34000041, 0x11002000)  # cbz w1,join; add w0,w0,#8
    # An independent range failure writes W0. The in-range bypass still
    # returns all of X0 without touching the divisor.
    scaled = (BTI, PACIASP, 0x39401029, 0x6B02013F, 0x5400010D,  # cmp; b.le zero
              0x340000A2, 0x39402428, 0x0B080009,  # cbz w2,join; ldrb; add
              0x51000529, 0x1AC80D20, AUTIASP, RET,  # sub; sdiv w0,w9,w8
              0x2A1F03E0, AUTIASP, RET)  # mov w0,wzr
    bodies = [(0x400, "conditional_bits", guarded),
              (0x440, "conditional_add", (*update, RET)),
              (0x480, "word_at_join", (*update, 0x2A0003E0, RET)),  # mov w0,w0
              (0x4C0, "conditional_scale", scaled)]
    for opts, base in kernel_body_pairs(folder, "word-write", bodies):
        for pc, name, _ in bodies:
            width = 32 if name == "word_at_join" else 64
            for text in kernel_sources(neverd, opts, base + pc, folder / "word-write.c"):
                symbol = rf"(?:{name}|sub_{base + pc:X})"
                assert re.search(rf"\b{symbol}\(u?int{width}_t arg0,", text), text
                assert re.search(r"\breturn [^;]+;", text), text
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


def check_private_termination(neverd, folder):
    # Embedded labels bound a pre-screen, not the proof. A nested call
    # cannot return past BUG, but WARN and a branch bypassing the call can.
    start, base, entry, shim, callee, table = 0x1800, 0x780000, 0x400, 0x500, 0x600, 0x800
    path = folder / "private-end.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    labels = [(entry, "Ttest_outer"), (shim, "tforward"), (shim + 24, "Tafter_forward"),
              (callee, "tinner"), (callee + 8, "tlocal_label"), (callee + 16, "Tafter_inner"),
              (table, "D__start___bug_table"), (table + 8, "D__stop___bug_table")]
    for case in ("fatal", "warning", "bypass", "later-return",
                 "final-call", "internal-label"):
        # The next labelled span starts immediately after BL. It may be a
        # new routine, or just the local epilogue of a returning wrapper.
        extra = [(shim + 16, "tepilogue")] if case in ("final-call", "internal-label") else []
        data = make_image(start, extra_symbols=labels + extra, version="5.10.0")
        struct.pack_into("<6I", data, entry, BTI, PUSH_LR, branch(entry + 8, shim) | 1 << 31,
                         0xD28005E0, POP_LR, RET)  # mov x0, #47
        guard = cbz_w1(shim + 8, shim + 16) if case == "bypass" else NOP
        struct.pack_into("<6I", data, shim, BTI, PUSH_LR, guard,
                         branch(shim + 12, callee) | 1 << 31, POP_LR, RET)
        trap = NOP if case in ("later-return", "internal-label") else 0xD4210000
        struct.pack_into("<4I", data, callee, BTI, trap, add_w0(7), RET)
        struct.pack_into("<iH", data, table, callee + 4 - table, int(case == "warning"))
        path.write_bytes(data)
        for src in kernel_sources(neverd, opts, base + entry, folder / "private-end.c"):
            returns = case not in ("fatal", "final-call")
            assert bool(re.search(r"\b(?:47|0x2F)\b", src, re.I)) == returns, (case, src)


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
        cases.append(("__kvm_nvhe_hyp_panic", False, "W"))
    for name, terminal, binding in cases:
        target = start + (0x120 if binding == "T" else 0x300)
        symbols = [(entry, "Ttest_terminal_call"), (target, binding + name)]
        data = make_image(start, contexts=True, version="6.12.0", extra_symbols=symbols)
        body = [BTI, PUSH_LR, branch(entry + 8, target) | 1 << 31]
        tail = [0xFFFFFFFF] if terminal else [0xD28005E0, POP_LR, RET]  # mov x0, #47
        struct.pack_into(f"<{len(body + tail)}I", data, entry, *body, *tail)
        struct.pack_into("<II", data, target, BTI, 0xD61F0200 if terminal else RET)
        kind = {"T": "global", "t": "local", "W": "weak"}[binding]
        path = folder / (kind + name + (".vmlinux" if elf else ".Image"))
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


def check_hyp_va_callback(neverd, folder, *, elf):
    """Replay all five tied X registers; no joining across another entry."""
    start, base = 0x240, 0x780000
    entry, callback = start + 0x308, start + 0x328
    site, record = entry + 8, start + TABLE_OFFSET + 12
    name = "kvm_update_va_mask"
    for case in ("modern", "legacy", "unknown", "interior", "untied",
                 "wrong-rotate", "wrong-cap", "lone-legacy", "mixed-legacy",
                 "overlap", "inner-edge", "inner-symbol", "late-peer-legacy",
                 "inner-peer-legacy", "alias-peer-legacy"):
        symbol = "other_patch" if case == "unknown" else name
        data = make_image(start, layout="pc-relative", version="6.18.0",
                          extra_symbols=[(entry, "Ttranslate"), (callback, "T" + symbol),
                                         (callback + 8, "Tpeer"), (callback + 16, "Tend"),
                                         *([(site + 8, "Tinner")] if case == "inner-symbol" else [])])
        # AND x0,#1; ROR #1; ADD #0; ADD #0,LSL #12; ROR #63.
        words = [0x92400000, 0x93C00400, 0x91000000, 0x91400000, 0x93C0FC00]
        if case == "untied":
            words[1] |= 1 << 16
        if case == "wrong-rotate":
            words[4] ^= 1 << 10
        jump = cbz_w1(entry + 4, site + 4) if case == "inner-edge" else NOP
        struct.pack_into("<8I", data, entry, BTI, jump, *words, RET)
        struct.pack_into("<4I", data, callback, BTI, RET, BTI, RET)
        target = callback + (4 if case == "interior" else 0)
        cap = 125 if case.endswith("legacy") else 0x8002 if case == "wrong-cap" else 0x8001
        struct.pack_into("<iiHBB", data, record, site - record, target - (record + 4),
                         cap, 20, 0)
        if case.endswith("legacy") and case != "lone-legacy":
            peer = {"inner-peer-legacy": callback + 4, "alias-peer-legacy": site + 4}.get(
                case, callback + 8)
            at = record + 16
            if case == "late-peer-legacy":
                struct.pack_into("<iHBB", data, at, callback - at, cap + 1, 4, 0)
                at += 12
            struct.pack_into("<iHBB", data, at, peer - at,
                             cap + 1 if case == "mixed-legacy" else cap, 4, 0)
        if case == "overlap":
            struct.pack_into("<i", data, record + 12, site + 16 - (record + 12))
        path = folder / (case + (".vmlinux" if elf else ".Image"))
        if elf:
            path.write_bytes(linked_elf(data, start, base, merge_table=True,
                                        extra_symbols=[("translate", 0x12, 1, entry, 32),
                                                       (symbol, 0x12, 1, callback, 8),
                                                       *([("inner", 0x12, 1, site + 8, 12)]
                                                         if case == "inner-symbol" else [])]))
            opts = [str(path)]
        else:
            path.write_bytes(data)
            opts = [str(path), "--loader=binary", "--processor=aarch64",
                    f"--load-base={base:#x}"]
        for text in kernel_sources(neverd, opts, base + entry, folder / "hyp-va.c"):
            valid = case in ("modern", "legacy")
            assert text.count(".long kvm_update_va_mask - .") == valid, (case, text)
            if valid:
                assert (r"and %x0, %x0, #1\nror %x0, %x0, #1\nadd %x0, %x0, #0\n"
                        r"add %x0, %x0, #0, lsl #12\nror %x0, %x0, #63") in text, text
                assert r".byte 20, 0" in text and '"+r"(__hyp_va)' in text, text
                assert re.search(rf'"i"\(\s*(?:{cap}|{cap:#x})[uUlL]*\s*\)', text, re.I), text
                assert "return " in text and "__builtin_trap" not in text, text


def check_physvirt_callback(neverd, folder, *, elf):
    """A 5-word ALTERNATIVE_CB changes the offset, not a CFG selector."""
    start, base = 0x240, 0x780000
    entry, callback = start + 0x308, start + 0x330
    record = start + TABLE_OFFSET + 12
    name = "kvm_patch_physvirt_offset"
    for case in ("valid", "subtract", "joined", "unknown", "interior", "no-bit", "wrong-cap",
                 "overlap", "changed", "shifted", "other-temp", "same-register", "inner-edge"):
        site = entry + (12 if case == "joined" else 4)
        symbol = "other_patch" if case == "unknown" else name
        data = make_image(start, layout="pc-relative", version="6.18.0",
                          extra_symbols=[(entry, "Ttranslate"), (callback, "T" + symbol),
                                         (callback + 8, "Tafter_patch")])
        # MOVZ X12, #0; NOP x3; ADD X0, X0, X12
        temp = 0 if case == "same-register" else 12
        add = 0x8B000000 | (temp << 16)
        if case == "subtract":
            add |= 1 << 30
        if case == "shifted":
            add |= 1 << 10
        if case == "other-temp":
            add = 0x8B010000
        first = cbz_w1(entry, site + 4) if case == "inner-edge" else BTI
        struct.pack_into("<7I", data, site - 4, first, 0xD2800000 | temp, NOP,
                         ISB if case == "changed" else NOP, NOP, add, RET)
        if case == "joined":
            # One path does a store before reaching the common patch.
            # Tail duplication must not register a second physical site.
            struct.pack_into("<3I", data, entry, BTI, cbz_w1(entry + 4, site),
                             0xB9000040)  # str w0, [x2]
        struct.pack_into("<2I", data, callback, BTI, RET)
        target = callback + (4 if case == "interior" else 0)
        cap = {"no-bit": 1, "wrong-cap": 0x8002}.get(case, 0x8001)
        struct.pack_into("<iiHBB", data, record, site - record, target - (record + 4),
                         cap, 20, 0)
        if case == "overlap":
            struct.pack_into("<i", data, record + 12, site + 8 - (record + 12))
        path = folder / (case + (".vmlinux" if elf else ".Image"))
        if elf:
            path.write_bytes(linked_elf(data, start, base, merge_table=True,
                                        extra_symbols=[("translate", 0x12, 1, entry, site + 24 - entry),
                                                       (symbol, 0x12, 1, callback, 8)]))
            opts = [str(path)]
        else:
            path.write_bytes(data)
            opts = [str(path), "--loader=binary", "--processor=aarch64",
                    f"--load-base={base:#x}"]
        for text in kernel_sources(neverd, opts, base + entry, folder / "physvirt.c"):
            recognized = case in ("valid", "subtract", "joined")
            assert text.count(".long kvm_patch_physvirt_offset - .") == recognized, (case, text)
            if recognized:
                assert r"movz %x0, #0\nnop\nnop\nnop\nadd %x0, %x0, xzr" in text, text
                assert r".byte 20, 0" in text and "__alternative_applied" not in text, text
                assert re.search(r'"i"\(\s*(?:32769|0x8001)[uUlL]*\s*\)', text, re.I), text
                assert "return " in text and (" - " if case == "subtract" else " + ") in text, text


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
                alias=False, llvm=False):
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
        for text in listing("sve_flush_live", flush, llvm=True, **options):
            assert "naked" in text and "wrffr" in text and "pfalse p15" in text, text
            assert not re.search(r"\bvoid sve_flush_live\(uint8_t \w+, uint64_t \w+\)", text), text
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

    def check_guest(name, text, route, count):
        # Fast tracks pointer arguments but not their pointee types.
        pair = r"void \*\w+, void \*\w+" if route == 1 else r"void\* \w+, uint32_t\* \w+"
        if count:
            flag = r", int32_t \w+" if count == 3 else ""
            assert re.search(rf"\bvoid {name}\({pair}{flag}\)", text), text
        else:
            assert not re.search(rf"\bvoid {name}\({pair}", text), text

    # Identical code sets X2 internally. For Android, the common branch
    # must establish whether its guest wrapper takes the unused argument.
    guest = [BTI, 0xD2800022, *save[1:]]
    for version, count in (("6.12.0-android16-test", 3), ("6.18.0-android17-test", 3),
                           ("6.6.0-android15-test", 2), ("6.6.0-android16-test", 0),
                           ("5.10.0-android13-test", 0), ("unknown", 0)):
        for route, text in enumerate(listing("__sve_save_state", guest, version=version, llvm=True)):
            assert "naked" in text and "rdffr" in text, text
            if route < 2:
                assert ("sve_pffr" in text) == bool(count), text
                assert ("save_ffr" in text) == (count == 3), text
            check_guest("__sve_save_state", text, route, count)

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
    # In contrast, the upstream caller acquired its third argument in
    # 6.10. Neither declaration should depend on the presence of BTI.
    for name, words in (("__sve_save_state", guest), ("__sve_restore_state", restore)):
        for version, count in (("6.6.0", 2), ("6.12.0", 3)):
            for route, text in enumerate(listing(name, words, version=version, llvm=True)):
                check_guest(name, text, route, count)
    for options in ({"alias": True}, {"binding": "W"}, {"version": "unknown"},
                    {"version": "6.12.0-android15-test"}):
        for text in listing("__sve_restore_state", restore, **options):
            assert "sve_pffr" not in text and "restore_ffr" not in text, text
    for index, mask in ((1, 32), (34, 1), (-5, 32)):
        bad = restore.copy()
        bad[index] ^= mask  # X2 setup, branch or status pointer
        for text in listing("__sve_restore_state", bad):
            assert "sve_pffr" not in text and "restore_ffr" not in text, text
    # Loading P0 cannot justify a guest declaration for WRFFR P1. The
    # general physical context path can still preserve the exact assembly.
    bad = restore.copy()
    bad[36] ^= 32
    for route, text in enumerate(listing("__sve_restore_state", bad, llvm=True)):
        assert "sve_pffr" not in text and "restore_ffr" not in text, text
        check_guest("__sve_restore_state", text, route, 0)
        if route == 1:
            assert "naked" not in text and "__wrffr(1)" in text, text
        else:
            assert "naked" in text and "wrffr p0" not in text, text
            assert "ldr p0, [x0]" in text and "wrffr p1.b" in text, text
            assert "cbz x2, .+12" in text and "ldr p15," in text, text


def check_register_alternatives(neverd, folder):
    """A boot patch can change the system register, not the incoming GPR."""
    start, pc, storage = 0x1800, 0x640, 0x780
    for variant in ("vhe", "register", "duplicate", "shared"):
        for elf in (False, True):
            base = 0x680000 if elf else 0
            data = make_image(start, extra_symbols=[(pc, "Tswap_offset")])
            # MSR TPIDR_EL1, X0; MRS X0, TPIDR_EL1; RET. Both instructions
            # switch to EL2 on the same capability in the positive fixture.
            for i in range(2):
                site, repl = pc + i * 4, storage + i * 4
                old, new = 0xD518D080 | i << 21, 0xD51CD040 | i << 21
                if variant == "register":
                    new |= 1
                struct.pack_into("<I", data, site, old)
                struct.pack_into("<I", data, repl, new)
                record = start + TABLE_OFFSET + i * 12
                struct.pack_into("<iiHBB", data, record, site - record,
                                 repl - record - 4, 33, 4, 4)
                if variant in ("duplicate", "shared"):
                    other = record + 2 * 12
                    src = site if variant == "duplicate" else site + 0x40
                    dst = repl if variant == "shared" else repl + 0x40
                    struct.pack_into("<I", data, src, old)
                    struct.pack_into("<I", data, dst, new)
                    struct.pack_into("<iiHBB", data, other, src - other,
                                     dst - other - 4, 34, 4, 4)
            struct.pack_into("<I", data, pc + 8, RET)
            path = folder / ("swap.elf" if elf else "swap.Image")
            syms = [("swap_offset", 0x12, 1, pc, 12)]
            path.write_bytes(linked_elf(data, start, base, extra_symbols=syms) if elf else data)
            opts = [str(path)] if elf else [str(path), "--loader=binary", "--processor=aarch64"]
            for text in kernel_sources(neverd, opts, base + pc, folder / "swap.c"):
                count = 2 if variant == "vhe" else 0
                assert text.count(".pushsection .altinstructions") == count, text
                assert text.count("tpidr_el1") == 2 and text.count("tpidr_el2") == count, text
                assert "__builtin_trap" not in text and "return " in text, text
                if count:
                    # Preserve a single read, not two MRS instructions
                    # selected by an extra runtime branch.
                    assert "661: mrs %x0, tpidr_el1" in text, text
                    assert "663: mrs %x0, tpidr_el2" in text, text


def check_load_alternatives(neverd, folder):
    """The patched load must keep its address, result, width and ordering."""
    start, pc, storage = 0x1800, 0x640, 0x780
    for variant in ("rcpc", "acquire", "unrelated", "ambiguous", "shared", "partial"):
        for elf in (False, True):
            base = 0x680000 if elf else 0
            data = make_image(start, extra_symbols=[(pc, "Tread_fields")])
            for i in range(4):
                # Each pair uses the same Rt and Rn. LDR is unsigned offset zero.
                regs = (i << 30) | (i << 5) | (8 + i)
                ldr, ldar, ldapr = (op | regs for op in (0x39400000, 0x08DFFC00, 0x38BFC000))
                old, new = (ldar, ldapr) if variant == "rcpc" else (ldr, ldar)
                if variant == "unrelated":
                    # Different address, output, access width, or offset.
                    new ^= (32, 1, 1 << 30, 0)[i]
                    if i == 3:
                        old |= 1 << 10
                site, repl = pc + i * 4, storage + i * 4
                struct.pack_into("<I", data, site, old)
                struct.pack_into("<I", data, repl, new)
                record = start + TABLE_OFFSET + i * 12
                struct.pack_into("<iiHBB", data, record, site - record,
                                 repl - record - 4, 37 + i, 4, 4)
                if variant == "ambiguous":
                    # A second owner of the original word (even), or a
                    # different site claiming the same storage (odd).
                    other_site = site + (0x40 if i % 2 else 0)
                    other_copy = repl + (0 if i % 2 else 0x40)
                    struct.pack_into("<I", data, other_site, old)
                    struct.pack_into("<I", data, other_copy, new)
                    other = record + 4 * 12
                    struct.pack_into("<iiHBB", data, other, other_site - other,
                                     other_copy - other - 4, 41 + i, 4, 4)
                if variant == "shared" or (variant == "partial" and i == 0):
                    # This ordinary patch is not a supported load pair.
                    # It still claims its bytes (including a partial overlap).
                    other_site = pc + 0x40 + 8 * i
                    struct.pack_into("<II", data, other_site, old | (1 << 10), NOP)
                    other = record + 4 * 12
                    size = 8 if variant == "partial" else 4
                    struct.pack_into("<iiHBB", data, other, other_site - other,
                                     repl - other - 4, 41 + i, size, size)
            # Consume all four results. Replacement storage is not a continuation.
            struct.pack_into("<4I", data, pc + 16, 0x8B090108, 0x8B0B014A, 0x8B0A0100, RET)
            path = folder / ("loads.elf" if elf else "loads.Image")
            symbols = [("read_fields", 0x12, 1, pc, 32)]
            path.write_bytes(linked_elf(data, start, base, extra_symbols=symbols) if elf else data)
            opts = [str(path)] if elf else [str(path), "--loader=binary", "--processor=aarch64"]
            for text in kernel_sources(neverd, opts, base + pc, folder / "loads.c"):
                count = {"rcpc": 4, "acquire": 4, "partial": 2}.get(variant, 0)
                assert text.count(".pushsection .altinstructions") == count, text
                assert "__builtin_trap" not in text and "return " in text, text
                if not count:
                    continue
                assert text.count("ldar ") == 2, text
                small = int(variant != "partial")
                assert text.count("ldarb ") == small and text.count("ldarh ") == small, text
                stem = "ldapr" if variant == "rcpc" else "ldr"
                assert text.count(stem + " ") == 2 and text.count(stem + "b ") == small, text
                assert text.count(stem + "h ") == small and text.count('"memory"') == count, text

    # A patched read does not implicitly redefine x1..x3 at the call.
    callee = pc + 0x80
    data = make_image(start, extra_symbols=[(pc, "Tpass_fields"), (callee, "Tfold_fields")])
    struct.pack_into("<6I", data, pc, BTI, PUSH_LR, 0xF9400008,
                     branch(pc + 12, callee) | 1 << 31, POP_LR, RET)
    struct.pack_into("<5I", data, callee, BTI, 0x8B010000, 0x8B020000, 0x8B030000, RET)
    struct.pack_into("<I", data, storage, 0xC8DFFC08)
    record = start + TABLE_OFFSET
    struct.pack_into("<iiHBB", data, record, pc + 8 - record, storage - record - 4, 42, 4, 4)
    path = folder / "pass.Image"
    path.write_bytes(data)
    opts = [str(path), "--loader=binary", "--processor=aarch64"]
    for text in kernel_sources(neverd, opts, pc, folder / "pass.c"):
        assert "__builtin_trap" not in text and ".pushsection .altinstructions" in text, text
        # The memory operand makes arg0 a pointer. LLVM may materialize
        # its full-width integer conversion before the call.
        cast = re.search(r"\b(\w+) = \(uint64_t\)arg0;", text)
        first = re.escape(cast[1]) if cast else r"(?:\(uintptr_t\))?arg0"
        if cast:
            assert len(re.findall(rf"\b{first} = ", text)) == 1, text
        assert re.search(rf"(?:fold_fields|sub_{callee:X})\({first}, arg1, arg2, arg3\);", text), text


def check_priority_mask_patches(neverd, folder):
    """irqflags.h changes the register, the saved condition and both MSRs."""
    start, fn, storage = 0x1800, 0x640, 0x780
    # MRS X11,DAIF; AND W12,W11,#0x80; CBNZ W12,restore; MOV W12,#0x60;
    # MSR DAIFSet,#2; restore: MSR DAIF,X11; MOV W0,W12; RET.
    words = (0xD53B422B, 0x1219016C, 0x3500006C, 0x52800C0C,
             0xD50342DF, 0xD51B422B, 0x2A0C03E0, RET)
    for variant in ("image", "elf", "unrelated"):
        elf = variant == "elf"
        base = 0x680000 if elf else 0
        data = make_image(start, extra_symbols=[(fn, "Tsave_restore")])
        struct.pack_into(f"<{len(words)}I", data, fn, *words)
        for i, (index, replacement) in enumerate((
                (0, 0xD538460B), (1, 0x521B096C),  # ICC_PMR_EL1, EOR #0xe0
                (4, 0xD518460C), (5, 0xD518460B))):
            site, repl = fn + 4 * index, storage + 4 * i
            record = start + TABLE_OFFSET + 12 * i
            struct.pack_into("<iiHBB", data, record, site - record,
                             repl - record - 4, 27, 4, 4)
            if variant == "unrelated":
                # Mismatched saved register, test input or IRQ mask.
                replacement ^= (1, 32, 0x20, 1)[i]
            struct.pack_into("<I", data, repl, replacement)
        path = folder / ("priority.elf" if elf else "priority.Image")
        symbols = [("save_restore", 0x12, 1, fn, len(words) * 4)]
        path.write_bytes(linked_elf(data, start, base, extra_symbols=symbols) if elf else data)
        opts = [str(path)] if elf else [str(path), "--loader=binary", "--processor=aarch64"]
        for text in kernel_sources(neverd, opts, base + fn, folder / "priority.c"):
            assert '__arm_rsr64("daif")' in text and '__arm_wsr64("daif",' in text, text
            assert "msr daifset, #0x2" in text and "__builtin_trap" not in text, text
            count = 0 if variant == "unrelated" else 4
            assert text.count(".pushsection .altinstructions") == count, text
            assert text.count("icc_pmr_el1") == (3 if count else 0), text


def check_maintenance_patches(neverd, folder):
    """An alternative need not branch to change the observable system operations."""
    start, fn, storage = 0x1800, 0x640, 0x780
    ish, aside, sb = 0xD5033B9F, 0xD5088349, 0xD50330FF
    for elf in (False, True):
        base = 0x540000 if elf else 0
        data = make_image(start, extra_symbols=[(fn, "Tflush_or_barrier")])
        # The first record repeats a TLBI with the same Xt operand.
        code = [BTI, 0xAA1F03E9, aside]  # MOV X9,XZR; TLBI ASIDE1IS,X9
        for i, (old, new) in enumerate((
                ((NOP, NOP), (ish, aside)),
                ((CVAU,), (0xD50B7E20,)),  # DC CIVAC,X0
                ((DSB, ISB), (sb, NOP)),
                ((NOP, NOP, NOP), (0xD508751F, 0xD503379F, ISB)),
                ((NOP,), (0xD5033BBF,)),
                ((ISB,), (ISB,)),  # Identical arms must not invent a selector.
        )):
            site, repl = fn + len(code) * 4, storage + i * 16
            record = start + TABLE_OFFSET + i * 12
            struct.pack_into("<iiHBB", data, record, site - record, repl - record - 4,
                             20 + i, 4 * len(old), 4 * len(new))
            struct.pack_into(f"<{len(new)}I", data, repl, *new)
            code.extend(old)
            code.append(NOP)
        code.extend((ish, add_w0(7), RET))
        struct.pack_into(f"<{len(code)}I", data, fn, *code)
        path = folder / ("maintenance.elf" if elf else "maintenance.Image")
        symbols = [("flush_or_barrier", 0x12, 1, fn, len(code) * 4)]
        path.write_bytes(linked_elf(data, start, base, extra_symbols=symbols) if elf else data)
        opts = [str(path)] if elf else [str(path), "--loader=binary", "--processor=aarch64"]
        for text in kernel_sources(neverd, opts, base + fn, folder / "maintenance.c"):
            assert text.count("tlbi aside1is") == 2 and text.count("__dsb(") == 4, text
            assert "dc cvau" in text and "dc civac" in text and "ic iallu" in text, text
            assert "__dmb(" in text and '"sb"' in text and "__builtin_trap" not in text, text
            assert '"r"(0)' not in text and text.count(".pushsection .altinstructions") == 5, text


def check_pstate_register_writes(neverd, folder):
    # __arm_wsr64("pan", ...) selects MSR (immediate), not MSR PAN, Xn.
    # Keep the immediate and register forms distinct even in the same body.
    words = (0xD500419F, 0xD5184260, 0xD5184280, 0xD5184200, 0xD5184300,
             0xD5184320, 0xD51B42A0, 0xD51B42C0, 0xD51B42E0, 0xD5384260, RET)
    path = folder / "pstate.bin"
    path.write_bytes(struct.pack(f"<{len(words)}I", *words))
    opts = [str(path), "--loader=binary", "--processor=aarch64"]
    for text in kernel_sources(neverd, opts, 0, folder / "pstate.c"):
        assert "msr pan, #0x1" in text and '__arm_rsr64("pan")' in text, text
        assert re.findall(r'__arm_wsr64\("([^"]+)"', text) == [
            "s3_0_c4_c2_3", "s3_0_c4_c2_4", "s3_0_c4_c2_0", "s3_0_c4_c3_0",
            "s3_0_c4_c3_1", "s3_3_c4_c2_5", "s3_3_c4_c2_6", "s3_3_c4_c2_7",
        ], text


def check_timed_waits(neverd, folder):
    """Both timeouts read a full X register and leave X0 live."""
    path = folder / "timed-waits.bin"
    path.write_bytes(struct.pack("<7I",
        0xD5031021, 0xD5031001,  # wfit x1; wfet x1
        0xD503101F, 0x92800001,  # wfet xzr; mov x1, #-1
        0xD5031021, 0x91001000, RET))  # wfit x1; add x0, x0, #4
    opts = [str(path), "--loader=binary", "--processor=aarch64"]
    for text in kernel_sources(neverd, opts, 0, folder / "timed-waits.c"):
        waits = re.findall(r'__asm__ volatile\("msr s0_3_c1_c0_([01]), %x0"'
                           r' : : "r"\(\(uint64_t\)\((.*?)\)\) : "memory"\)', text)
        assert [field for field, _ in waits] == list("1001"), text
        assert re.search(r'\bstart\([^,]+,[^)]+\)', text), text
        assert 'return ' in text and '= __asm__' not in text, text
        assert '__builtin_trap' not in text, text


def kernel_body_pairs(folder, stem, bodies, *, symbol_prefixes=(), version="5.10.0",
                      data_symbols=(), btf=b"", elf_aliases=()):
    """Emit the same nonoverlapping routines as a raw Image and a relocated ELF."""
    start = 0x1800
    data = make_image(start, version=version,
                      extra_symbols=[(pc, "T" + name) for pc, name, _ in bodies] + list(data_symbols),
                      symbol_prefixes=symbol_prefixes)
    symbols = []
    end = 0
    for pc, name, body in bodies:
        assert end <= pc and pc + len(body) * 4 <= start, name
        struct.pack_into(f"<{len(body)}I", data, pc, *body)
        symbols.append((name, 0x12, 1, pc, len(body) * 4))
        end = pc + len(body) * 4
    for elf, base in ((False, 0x641000), (True, 0x820000)):
        path = folder / (stem + (".elf" if elf else ".Image"))
        if elf:
            blob = linked_elf(data, start, base, extra_symbols=[*symbols, *elf_aliases], rodata=btf,
                              rodata_name=".BTF")
        elif btf:
            blob = data.copy()
            assert end + len(btf) <= start
            blob[end:end + len(btf)] = btf
        else:
            blob = data
        path.write_bytes(blob)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        yield opts, base


def check_atomic_forwarding(neverd, folder):
    """A register argument can cross an atomic update, but not its own redefinition."""
    callee, first = 0x680, 0x800
    bodies = [(callee, "add_words", (BTI, 0x8B010000, RET))]
    sb = 0xD50330FF
    stset = (0xD2800408, 0xF828305F)  # MOV X8,#32; STSET X8,[X2]
    # LDXR X8,[X2]; ORR X8,X8,#32; STXR W9,X8,[X2]; CBNZ W9,retry
    retry = (0xC85F7C48, 0xB27B0108, 0xC8097C48, 0x35FFFFA9)
    for i, (name, setup) in enumerate((
            ("through_sb", (sb,)),
            ("through_lse", stset),
            ("through_loop", retry),
            ("through_both", (sb, *retry)),
            ("set_second", (*stset, 0xD28000E1)),  # MOV X1,#7
            ("define_second", (0xD2800408, 0xF8E83041)),  # LDSETAL X8,X1,[X2]
    )):
        pc = first + i * 64
        words = (BTI, PUSH_LR, *setup)
        call = branch(pc + 4 * len(words), callee) | 1 << 31
        bodies.append((pc, name, (*words, call, POP_LR, RET)))
    for opts, base in kernel_body_pairs(folder, "atomic", bodies):
        for pc, name, _ in bodies[1:]:
            for text in kernel_sources(neverd, opts, base + pc, folder / "atomic.c"):
                assert "__builtin_trap" not in text, text
                body = text.split(") {", 1)[1]
                if name in ("through_sb", "through_both"):
                    assert '"sb"' in body, text
                if name in ("through_loop", "through_both"):
                    assert "__builtin_arm_ldrex" in body and "__builtin_arm_strex" in body, text
                if name in ("through_lse", "set_second", "define_second"):
                    assert re.search(r"__builtin_arm_ldset|__atomic_fetch_or", body), text
                call = re.search(rf"(?:add_words|sub_{base + callee:X})\(arg0, (.+)\);", body)
                assert call, text
                if name == "set_second":
                    assert call[1] in ("7", "(uint64_t)7"), text
                elif name == "define_second":
                    assert re.search(rf"\b{re.escape(call[1])} = (?:__builtin_arm_ldset|__atomic_fetch_or)",
                                     body), text
                else:
                    assert call[1] == "arg1", text


def check_page_table_install(neverd, folder):
    # The host C call consumes (addr, force_nc). X0-X2 enter the private
    # HVC, and X3 is output-only. Resolve a named handler at a different
    # table position in each carrier, not a particular kernel's ordinal.
    start, sync, host, handler, table = 0x1800, 0x600, 0x640, 0x680, 0x900
    for elf, base in ((False, 0x641000), (True, 0x820000)):
        slot = 1 if elf else 2
        name = "pkvm_host_set_stage2_memattr"
        bodies = [
            (sync, "mte_sync_tags", (BTI, 0xF9000001, RET)),
            # Exercise both a W1 and an X1 transfer to the private HVC.
            (host, name, (BTI, 0x2A0103E2 if elf else 0xAA0103E2,
                          0xAA0003E1, 0x52800000 | slot << 5,
                          0x72B8C000, 0xD4000002, RET)),
            (handler, "__kvm_nvhe_handle___" + name, (BTI, 0xA9408801, RET)),
            (handler + 16, "__kvm_nvhe_handle___unknown", (BTI, RET)),
        ]
        for setter, label, wide in ((0x700, "set_pmd_at", False), (0x800, "set_pte_at", True)):
            # Save the slot and descriptor in X19/X20 across the tag call.
            # The original four-slot ABI still uses mm and addr in X0/X1.
            pair = (0xAA0203F3, 0xAA0303F4) if wide else (0xAA0003F3, 0xAA0103F4)
            body = (BTI, PUSH_LR, 0xA9BF53F3, *pair, 0xB4000054,
                    branch(setter + 24, sync) | 1 << 31, 0xAA1303E0, 0x52800021,
                    branch(setter + 36, host) | 1 << 31, 0xF9000274, 0xA8C153F3, POP_LR, RET)
            caller = setter + 0x60
            setup = (0xD2800202, 0xD2800223) if wide else ()
            call = branch(caller + 16 + len(setup) * 4, setter) | 1 << 31
            bodies.extend(((setter, label, body),
                           (caller, "install_" + label, (BTI, PUSH_LR, 0xD28001C0, 0xD28001E1,
                                                        *setup, call, 0x52800000, POP_LR, RET))))
        symbols = [(pc, "T" + n, 4 * len(body)) for pc, n, body in bodies]
        symbols += [(table, "d__kvm_nvhe_host_hcall", 24), (table + 24, "dend_table", 8)]
        data = make_image(start, version="6.1.0",
                          extra_symbols=[(pc, n) for pc, n, _ in symbols],
                          symbol_prefixes=("Tset_p", "Tpkvm_host_", "Tmte_sync_"))
        for pc, _, body in bodies:
            struct.pack_into(f"<{len(body)}I", data, pc, *body)
        link = base if elf else 0xFFFF800012000000
        targets = [link + handler + 16] * 2
        targets[slot - 1] = link + handler
        struct.pack_into("<QQQ", data, table, 0, *targets)
        path = folder / ("install.elf" if elf else "install.Image")
        path.write_bytes(linked_elf(data, start, base, extra_symbols=[
            (n[1:], 0x12 if n[0] == "T" else 0x11, 1, pc, size)
            for pc, n, size in symbols]) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        for pc, label, _ in [bodies[1], *bodies[4:]]:
            for text in kernel_sources(neverd, opts, base + pc, folder / "install.c"):
                assert "__builtin_trap" not in text, text
                if pc == host:
                    assert text.count('"+r"') == 3 and text.count('"=r"') == 1, text
                    assert ' __asm__("x4")' not in text, text
                    operand = next(line for line in text.splitlines() if '__asm__("x2")' in line)
                    assert "force_nc" in operand and "uint8_t" not in operand, text
                    assert ("uint32_t" in operand) == elf, text
                elif label == "set_pmd_at":
                    assert "void set_pmd_at(void* slot, uint64_t value)" in text, text
                    assert "pkvm_host_set_stage2_memattr(" in text.split(") {", 1)[1], text
                elif label == "set_pte_at":
                    assert ("void set_pte_at(void* mm, uint64_t addr, void* slot, "
                            "uint64_t value)") in text, text
                else:
                    body = text.split(") {", 1)[1]
                    assert not re.search(r"\barg\d+", body), text
                    values = re.findall(r"0x[0-9A-F]+", body)
                    want = ["0xE", "0xF"]
                    if label.endswith("pte_at"):
                        want.extend(("0x10", "0x11"))
                    assert values == want, text


def check_smccc_registers(text, width):
    # Only the consumed prefix is tied; the other result registers
    # must be write-only. Values beyond the results are inputs only.
    assert text.count('"+r"') == min(width, 4), text
    assert text.count('"=r"') == max(4 - width, 0), text
    regs = re.findall(r'__asm__\("x(\d+)"\)', text)
    assert list(map(int, regs)) == list(range(max(width, 4))), text


def check_kvm_service_types(neverd, folder):
    """The BTF type, not the banner or spare argument registers, selects the API."""
    entry, init, target = 0x400, 0x600, 0x800
    hook = "kvm_init_hyp_services"
    donate = "__pkvm_host_donate_guest_sglist"
    for variant in ("two", "three", "wrong", "duplicate"):
        # ID 1 is int. Each record is followed by its pointer type.
        strings = bytearray(b"\0int\0")
        types = [1, 1 << 24, 4, 1 << 24 | 32]
        for i, name in enumerate(("kvm_vcpu", "list_head", "arm_smccc_res")):
            types.extend((len(strings), 4 << 24, 16, 0, 2 << 24, 2 + 2 * i))
            strings.extend(name.encode() + b"\0")
        types.extend((0, 13 << 24, 0, len(strings), 12 << 24 | 1, 8))
        strings.extend(hook.encode() + b"\0")
        count = 2 if variant == "two" else 3
        types.extend((0, 13 << 24 | count, 1, 0, 3, 0, 5))
        if count == 3:
            types.extend((0, 5 if variant == "wrong" else 7))
        types.extend((len(strings), 12 << 24, 10))
        if variant == "duplicate":
            types.extend((len(strings), 12 << 24, 10))
        strings.extend(donate.encode() + b"\0")
        payload = struct.pack(f"<{len(types)}I", *types)
        btf = (struct.pack("<HBB5I", 0xEB9F, 1, 0, 24, 0, len(payload),
                           len(payload), len(strings)) + payload + strings)

        # A fourth input is really used in the negative controls. A malformed
        # or ambiguous declaration must not hide it.
        arity = 4 if variant in ("wrong", "duplicate") else count
        body = [BTI, 0x8B010000]
        if arity == 4:
            body.extend((0x8B020000, 0x8B030000))
        body.extend((0x2A0003E0, RET))
        caller = [BTI, PUSH_LR, 0xD2800200, branch(entry + 12, init) | 1 << 31]
        caller.extend(0xD2800000 | (0x20 + i) << 5 | i for i in range(4))
        caller.extend((branch(entry + 32, target) | 1 << 31, POP_LR, RET))
        bodies = [(entry, "prepare_list", caller), (init, hook, [BTI, RET]),
                  (target, donate, body)]
        for opts, base in kernel_body_pairs(folder, "service-" + variant, bodies,
                                            btf=btf, version="6.12.0"):
            for text in kernel_sources(neverd, opts, base + entry, folder / "donate.c"):
                assert "no recovered" not in text and "__builtin_trap" not in text, text
                assert re.search(rf"\bvoid {hook}\(void\);", text), text
                assert re.search(rf"(?m)^ +{hook}\(\);", text), text
                call = re.search(rf"(?m)^ +.*\b(?:{donate}|sub_{base + target:X})\((.*)\);$", text)
                assert call and len(call[1].split(",")) == arity, text


def kvm_btf_records(*records):
    strings = bytearray(b"\0")

    def label(value):
        at = len(strings)
        strings.extend(value.encode() + b"\0")
        return at

    def section():
        payload = struct.pack(f"<{len(types)}I", *types)
        return (struct.pack("<HBB5I", 0xEB9F, 1, 0, 24, 0, len(payload),
                            len(payload), len(strings)) + payload + strings)

    # Types 1 and 2 are int and unsigned long. Each record is followed by its pointer.
    types = [label("int"), 1 << 24, 4, 1 << 24 | 32,
             label("unsigned long"), 1 << 24, 8, 64]
    for i, record in enumerate(records):
        types.extend((label(record), 4 << 24, 16, 0, 2 << 24, 3 + 2 * i))
    return types, label, section


def check_kvm_method_types(neverd, folder):
    """An unused last register still belongs to the callback, not to the HVC."""
    entry = 0x400
    name = "pviommu_unmap_pages"
    for variant in ("bound", "wrong-type", "ambiguous"):
        types, label, section = kvm_btf_records("iommu_domain", "iommu_iotlb_gather")
        # The implementation and the table member can have different
        # argument names. A different pointer type has the same ABI width.
        types.extend((0, 13 << 24 | 5, 2, 0, 4, 0, 2, 0, 2, 0, 2, label("gather"), 6))
        types.extend((label(name), 12 << 24, 7))
        types.extend((0, 13 << 24 | 5, 2, 0, 4, 0, 2, 0, 2, 0, 2, 0,
                      4 if variant == "wrong-type" else 6))
        types.extend((0, 2 << 24, 9))
        count = 2 if variant == "ambiguous" else 1
        types.extend((label("iommu_domain_ops"), 4 << 24 | count, count * 8))
        for i in range(count):
            types.extend((label("unmap_pages"), 10, i * 64))
        btf = section()
        bodies = [(entry, name, [BTI, 0x8B010000, 0x8B020000, 0x8B030000, RET])]
        for opts, base in kernel_body_pairs(folder, "method-" + variant, bodies,
                                            btf=btf, version="6.12.0"):
            for text in kernel_sources(neverd, opts, base + entry, folder / "unmap.c"):
                assert "no recovered" not in text and "__builtin_trap" not in text, text
                decl = re.search(rf"(?m)^(?:u?int64_t) (?:{name}|sub_{base + entry:X})\((.*)\) \{{", text)
                assert decl and len(decl[1].split(",")) == (5 if variant == "bound" else 4), text
                if variant == "bound":
                    assert decl[0].startswith("uint64_t ") and decl[1].count("*") == 2, text


def check_kvm_host_types(neverd, folder):
    init, page = "kvm_iommu_init_hyp", "pkvm_pgtable_stage2_map"
    for variant in ("shared", "wrong_pointer", "copied", "wrong_offset"):
        extra = variant == "wrong_pointer"
        copied = variant in ("copied", "wrong_offset")
        types, label, section = kvm_btf_records("kvm_iommu_ops", "kvm_hyp_memcache")
        tag, field = label("kvm_pgtable"), label("start_level")

        def receiver(record_id, offset):
            types.extend((tag, 4 << 24 | 1, 16, field, 2, offset, 0, 2 << 24, record_id))

        receiver(7, 0)
        types.extend((0, 2 << 24, 0))

        def function(name, type_id, params):
            types.extend((0, 13 << 24 | len(params), 1))
            for param in params:
                types.extend((0, param))
            types.extend((label(name), 12 << 24, type_id))

        function(init, 10, [4, 6] + ([2] if extra else []))
        function(page, 12, [8, 2, 2, 2, 2, 9, 1])
        # The optional native implementation is usable as a witness only
        # if each parameter agrees, not just each parameter's width.
        if copied:
            receiver(14, 64 if variant == "wrong_offset" else 0)
        function(page[1:], 16 if copied else 14, [15 if copied else 8, 2, 2, 2, 2, 4 if extra else 9, 1])
        btf = section()
        bodies = [(0x400, init, [BTI, 0x8B010000, 0x2A0003E0, RET]),
                  (0x600, page, [BTI, 0x8B010000, 0x8B020000, 0x8B030000,
                                 0x8B040000, 0x8B050000, 0x2A0003E0, RET])]
        bound = variant in ("shared", "copied")
        for opts, base in kernel_body_pairs(folder, f"host-{variant}", bodies,
                                            btf=btf, version="6.18.0"):
            for (entry, name, _), nargs in zip(bodies, (2 + extra, 7 if bound else 6)):
                for text in kernel_sources(neverd, opts, base + entry, folder / "host.c"):
                    assert "no recovered" not in text and "__builtin_trap" not in text, text
                    match = re.search(rf"(?m)^\w+ (?:{name}|sub_{base + entry:X})\((.*)\) \{{", text)
                    assert match and len(match[1].split(",")) == nargs, text
                    if name == init or bound:
                        assert match[0].startswith("int32_t ") and match[1].count("*") == 2, text


def check_kvm_range_calls(neverd, folder):
    """A single-function export must not forward stale arguments to a range helper."""
    entry, target = 0x400, 0x600
    for variant, receiver in (("unmap", "kvm_pgtable"), ("split", "kvm_vcpu")):
        helper = "__pkvm_pgtable_stage2_" + variant
        for proof in (False, True):
            types, label, section = kvm_btf_records(receiver if proof else "unrelated")
            types.extend((0, 13 << 24 | 3, 1, 0, 4, 0, 2, 0, 2))
            types.extend((label(helper), 12 << 24, 5))
            caller = [BTI, PUSH_LR]
            caller.extend(0xD2800000 | (0x10 + i) << 5 | i for i in range(8))
            caller.extend((branch(entry + len(caller) * 4, target) | 1 << 31,
                           POP_LR, RET))
            # The control really reads x7; a wrong receiver must not truncate it.
            last = 2 if proof else 7
            callee = [BTI, 0x8B010000, 0x8B000000 | last << 16, 0x2A0003E0, RET]
            if proof:
                # No locally recoverable return type at a nested indirect call.
                # The call uses a method from the receiver; x3-x7 are not its inputs.
                callee = [BTI, PUSH_LR, 0xF9400009, 0xD63F0120, POP_LR, RET]
            bodies = [(entry, "change_range", caller), (target, helper, callee)]
            stem = f"range-{variant}-{int(proof)}"
            for opts, base in kernel_body_pairs(folder, stem, bodies,
                                                btf=section(), version="6.18.0"):
                for text in kernel_sources(neverd, opts, base + entry, folder / "range.c"):
                    assert "no recovered" not in text and "__builtin_trap" not in text, text
                    call = re.search(rf"(?m)^ +.*\b(?:{helper}|sub_{base + target:X})\((.*)\);$", text)
                    assert call and len(call[1].split(",")) == (3 if proof else 8), text
                    if proof:
                        assert re.search(rf"\bint32_t (?:{helper}|sub_{base + target:X})\(", text), text


def check_linux_conduits(neverd, folder):
    # The C argument count, the input register bank and the four SMCCC
    # results are independent. PSCI forwards a nonconstant function ID.
    hvc, smc = 0xD4000002, 0xD4000003
    cases = [
        ("__kvm_nvhe_psci_call", None, smc, 4, 4),
        ("gunyah_hypercall_msgq_send", 0xC600801B, hvc, 6, 5),
        ("gh_hypercall_msgq_recv", 0xC600801C, hvc, 5, 5),
        ("other_vendor", 0xC600801B, hvc, 8, None),
        ("gh_hypercall_msgq_send", 0xC600801C, hvc, 8, None),
        ("gunyah_hypercall_msgq_recv", 0xC600801C, smc, 8, None),
        ("__kvm_nvhe_psci_cpu_on", None, hvc, 8, None),
    ]
    for hint in (False, True):
        entries = []
        for i, (name, selector, op, width, _) in enumerate(cases):
            # Define even the unused registers. Liveness alone cannot tell
            # which prefix is passed to the service.
            words = [BTI, *(0xD2800000 | r << 5 | r for r in range(1, 8))]
            if selector is not None:
                words += [0x52800000 | (selector & 65535) << 5,
                          0x72A00000 | ((selector >> 16) | int(hint)) << 5]
            words += [op, 0xAA0103E0, RET]
            entries.append((0x500 + i * 64, name, words))
        prefixes = ("T__kvm_nvhe_", "Tgunyah_", "Tgh_", "Tother_")
        for opts, base in kernel_body_pairs(folder, f"conduits-{hint}", entries,
                                            symbol_prefixes=prefixes, version="6.6.0"):
            for (pc, name, _), (_, _, _, width, arity) in zip(entries, cases, strict=True):
                if hint and not (arity == 5 and width in (5, 6)):
                    continue
                for text in kernel_sources(neverd, opts, base + pc, folder / "conduits.c"):
                    assert "__builtin_trap" not in text, text
                    check_smccc_registers(text, width)
                    if arity is not None:
                        sig = re.search(rf"\b{name}\(([^()]*)\) \{{", text)
                        assert sig and len(sig[1].split(",")) == arity, text


def check_psci_reset_calls(neverd, folder):
    # The relay can still hold the incoming X1 when it reaches a reset
    # path. Only an independently established nullary call excludes X1.
    relay, target = 0x400, 0x600
    name = "__kvm_nvhe_kvm_host_psci_handler"
    for method in ("pkvm_clear_pvmfw_pages", "pkvm_poison_pvmfw_pages",
                   "psci_cpu_on"):
        cleanup = method.startswith("pkvm_")
        callee = "__kvm_nvhe_" + method
        words = (BTI, 0xA9BE7BFD, 0xF9000BF3, 0xAA0003F3,
                 branch(relay + 16, target) | 1 << 31,
                 0x39400260, 0xF9400BF3, 0xA8C27BFD, RET)
        bodies = [(relay, name, words), (target, callee,
                  (BTI, NOP if cleanup else 0xB9400020, RET))]
        for opts, base in kernel_body_pairs(folder, method, bodies,
                                            symbol_prefixes=("T__kvm_nvhe_",)):
            for text in kernel_sources(neverd, opts, base + relay, folder / "relay.c"):
                assert "__builtin_trap" not in text, text
                sig = re.search(rf"(?m)^(\w+) {name}\(([^()]*)\) \{{", text)
                assert sig, text
                if cleanup:
                    assert sig[1] == "uint8_t" and "," not in sig[2], text
                    assert f"void {callee}(void);" in text and f"{callee}();" in text, text
                else:
                    assert "," in sig[2], text
                    assert re.search(rf"{callee}\([^;\n]*,.*\);", text), text


def check_private_kernel_arguments(neverd, folder):
    """Vary live inputs with the same version, including a read behind a call."""
    unmap, pfn = 0x480, 0x580
    for extra in (False, True):
        # Store nr_secs only in the loop variant. vmalloc_to_pfn takes X0;
        # X2 still contains the incoming value when the unrolled body calls it.
        body = (BTI, PUSH_LR, 0xF9000020, 0xB9000822 if extra else NOP,
                branch(unmap + 16, pfn) | 1 << 31, POP_LR, RET)
        bodies = [
            (unmap, "pkvm_unmap_module_sections", body),
            (pfn, "vmalloc_to_pfn", (BTI, 0xD34CFC00, RET)),
            (0x600, "__pkvm_load_el2_module",
             (BTI, 0xF9000020 if extra else NOP, 0xB9400000, RET)),
            (0x680, "__kvm_nvhe_kvm_host_psci_handler",
             (BTI, 0xB9000001 if extra else NOP, 0x39400000, RET)),
            (0x700, "pkvm_el2_mod_alloc_mod_direct", (BTI, 0x8B010000, RET)),
        ]
        counts = (2 + extra, 1, 1 + extra, 1 + extra, 2)
        prefixes = ("Tpkvm_", "Tvmalloc_", "T__pkvm_", "T__kvm_nvhe_")
        for opts, base in kernel_body_pairs(folder, f"modules-{extra}", bodies,
                                            symbol_prefixes=prefixes):
            for (pc, name, _), count in zip(bodies, counts, strict=True):
                if extra and pc in (pfn, 0x700):
                    continue
                for text in kernel_sources(neverd, opts, base + pc, folder / "modules.c"):
                    assert "__builtin_trap" not in text, text
                    sig = re.search(rf"(?m)^(\w+\s*\*?) {name}\(([^()]*)\) \{{", text)
                    assert sig and len(sig[2].split(",")) == count, text
                    if pc == unmap:
                        assert sig[1] == "void" and "vmalloc_to_pfn(" in text, text
                    if pc == 0x700:
                        assert "*" in sig[1], text


def check_kvm_guest_queries(neverd, folder):
    """A vendor UID and a KVM feature query consume only the selector."""
    hvc, smc = 0xD4000002, 0xD4000003
    # Leave values in x1-x7 and explicitly return a secondary result. A
    # different vendor can give the KVM feature number another meaning.
    cases = (
        ("kvm_init_hyp_services", 0x86000000, hvc, 1, 0xAA0303E0),  # mov x0,x3
        ("arm_smccc_hypervisor_has_uuid", 0x8600FF01, smc, 1, 0xAA0203E0),
        ("arch_is_gh_guest", 0x8601FF01, hvc, 1, 0x2A0103E0),  # SVE hint; mov w0,w1
        ("other_vendor", 0x86000000, hvc, 8, 0xAA0103E0),
    )
    for elf, base in ((False, 0x241000), (True, 0x820000)):
        inputs = [0xD2800000 | (0x30 + r) << 5 | r for r in range(1, 8)]
        bits = [(0x600 + i * 0x40, name,
                 (BTI, *inputs, 0x52800000 | (fid & 65535) << 5,
                  0x72A00000 | ((fid >> 16) | int(elf)) << 5, op, move, RET))
                for i, (name, fid, op, _, move) in enumerate(cases)]
        start = 0x2000
        data = make_image(start, version="6.12.0", extra_symbols=[
            (pc, "T" + name) for pc, name, _ in bits],
            symbol_prefixes=("Tkvm_", "Tarm_smccc_", "Tarch_is_", "Tother_"))
        for pc, _, body in bits:
            struct.pack_into(f"<{len(body)}I", data, pc, *body)
        path = folder / ("queries.elf" if elf else "queries.Image")
        path.write_bytes(linked_elf(data, start, base, extra_symbols=[
            (name, 0x12, 1, pc, 4 * len(body)) for pc, name, body in bits]) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        for (pc, _, _), (_, _, op, width, _) in zip(bits, cases, strict=True):
            for text in kernel_sources(neverd, opts, base + pc, folder / "queries.c"):
                assert "__builtin_trap" not in text, text
                assert ("hvc #0x0" if op == hvc else "smc #0x0") in text, text
                check_smccc_registers(text, width)
                assert re.search(r"(?m)^ +return (?!0;).+;", text), text


def check_sve_probe_arguments(neverd, folder):
    """A specialized bitmap probe consumes the vector length, not entry X0."""
    probe, read, caller = 0x680, 0x800, 0xA00
    # MOV W8,#1 or LDR X8,[X0]; MSR ZCR_EL1,X8; BL; LSR W8,W0,#4.
    # The second write keeps the observed VL live after the call.
    for case in ("global", "pointer", "other-reader", "other-probe"):
        name = "sve_probe_vqs" + ("_count" if case == "other-probe" else "")
        body = (BTI, PUSH_LR, 0xF9400008 if case == "pointer" else 0x52800028,
                0xD5181208, branch(probe + 16, read) | 1 << 31,
                0x53047C08, 0xD5181208, POP_LR, RET)
        # BTI C; RDVL X0,#1; RET vs a reader that observes entry X0.
        get_vl = (BTI, 0x91000400 if case == "other-reader" else 0x04BF5020, RET)
        bodies = [(probe, name, body), (read, "sve_get_vl", get_vl),
                  (caller, "probe_once", (PUSH_LR, 0x528000A0,
                                         branch(caller + 8, probe) | 1 << 31,
                                         0x52800120, POP_LR, RET))]
        if case == "global":
            init, other, copy, alias = 0xB00, 0xC00, 0xD00, 0xE00

            def initialize(pc):
                # Probe the map, then copy its 64 bytes to the partial map.
                return (PUSH_LR, 0xD2801000, branch(pc + 8, probe) | 1 << 31,
                        0xD2800800, 0xD2801001, 0x52800802,
                        branch(pc + 24, copy) | 1 << 31, POP_LR, RET)

            bodies.extend([(init, "sve_init_vq_map", initialize(init)),
                           (other, "sve_init_vq_map_count", initialize(other)),
                           (copy, "__memcpy", (BTI, RET)),
                           (alias, "__pi_sve_init_vq_map", initialize(alias))])
        for opts, base in kernel_body_pairs(folder, "probe-" + case, bodies):
            for text in kernel_sources(neverd, opts, base + probe, folder / "probe.c"):
                empty = re.search(r"^void sve_probe_vqs\((?:void)?\) \{", text, re.M)
                assert bool(empty) == (case == "global"), text
                if case == "global":
                    assert "no recovered" not in text and "__builtin_trap" not in text, text
                    assert text.lower().count('"zcr_el1"') == 2 and "sve_get_vl()" in text, text
                    assert not re.search(r"\breturn\s+[^;]", text), text
                if case == "pointer":
                    assert re.search(r"^.*sve_probe_vqs\([^)]*arg0", text, re.M), text
            if case == "global":
                for text in kernel_sources(neverd, opts, base + caller, folder / "caller.c"):
                    assert re.search(r"^ +sve_probe_vqs\(\);", text, re.M), text
                    assert "return 9;" in text and "__builtin_trap" not in text, text
                for pc in (init, other, alias):
                    for text in kernel_sources(neverd, opts, base + pc, folder / "map.c"):
                        assert re.search(r"^ +sve_probe_vqs\(\);", text, re.M), text
                        assert re.search(r"^ +.*\b__memcpy(?:_[0-9A-F]+)?\(", text, re.M), text
                        assert "__builtin_trap" not in text and "no recovered" not in text, text
                        if pc == init:
                            assert re.search(r"^void sve_init_vq_map\((?:void)?\) \{", text, re.M), text
                        assert bool(re.search(r"\breturn\s+[^;]", text)) == (pc != init), text


def check_kvm_timer_and_trace(neverd, folder):
    """Residual X0 in the IRQ setter and the trace record is not a return."""
    ctx, irq, trace, ordinary = 0x440, 0x500, 0x600, 0x700
    for flag in (False, True):
        # The setter returns an int. The timer consumes W0 locally and does
        # not forward it. Leave both arms of its conditional in the body.
        load = (BTI, PUSH_LR, 0xB9400000, 0x52800021, 0x52800022,
                branch(ctx + 20, irq) | 1 << 31, 0x34000040, 0xD5033BBF, POP_LR, RET)
        # Keep the id across the buffer lookup. The invalid flag can be
        # a constant in an outlined instance or supplied in W1.
        emit = (BTI, 0x340000C0, 0x2A0003E9, 0x2A0103EA if flag else 0x5280002A,
                0xD538D080, 0xB8002009, 0x3900180A, RET)  # mrs x0,tpidr_el1; stur; strb
        bodies = [(ctx, "kvm_timer_vcpu_load_gic", load),
                  (irq, "irq_set_irqchip_state", (BTI, 0x12000042, 0x0B010000, 0x0B020000, RET)),
                  (trace, "__kvm_nvhe_trace_host_hcall", emit),
                  (ordinary, "trace_host_hcall", (BTI, 0x11000400, RET)),
                  (0x800, "kvm_timer_should_fire", (BTI, 0x39400000, RET)),
                  (0x880, "kvm_timer_update_irq", (BTI, 0x39000001, 0x39000041, RET)),
                  (0x900, "kvm_vgic_map_is_active", (BTI, 0x38614800, RET)),
                  (0x980, "__kvm_nvhe_tracing_reserve_entry", (BTI, 0x91002000, RET)),
                  (0xA00, "__kvm_nvhe_tracing_commit_entry", (BTI, 0xD5033BBF, RET)),
                  # Update observes the flag from should_fire; it does not return it.
                  (0xB00, "kvm_timer_update_run",
                   (BTI, PUSH_LR, branch(0xB08, 0x800) | 1 << 31,
                    0x34000040, 0xD5033BBF, POP_LR, RET))]
        for opts, base in kernel_body_pairs(folder, f"event-{flag}", bodies):
            for (pc, name, _), nargs in zip(bodies, (1, 3, 1 + flag, 1, 1, 3, 2, 1, 0, 1)):
                if flag and pc != trace:
                    continue
                for text in kernel_sources(neverd, opts, base + pc, folder / "event.c"):
                    assert "no recovered" not in text and "__builtin_trap" not in text, text
                    header = re.search(rf"(?m)^(\w+\s*\*?) (?:{name}|sub_{base + pc:X})\((.*)\) \{{", text)
                    assert header, text
                    count = 0 if header[2] in ("", "void") else len(header[2].split(","))
                    assert count == nargs, text
                    assert (header[1] == "void") == (pc in (ctx, trace, 0x880, 0xA00, 0xB00)), text
                    if pc in (0x800, 0x900):
                        assert header[1] == "uint8_t", text
                    if pc == 0x980:
                        assert "*" in header[1], text
                    if pc in (ctx, 0xB00):
                        assert "__dmb(" in text and "if (" in text, text
                    if pc == trace:
                        assert "tpidr_el1" in text.lower(), text


def check_kvm_handler_inputs(neverd, folder):
    """Use the saved context reads, not the release or table index."""
    start, table = 0x2000, 0x1100
    # mov x19,x0; ldr x0,[x0,#8]; ldp x1,x2,[x19,#16]; ldr x3,[x19,#32]
    save, first, pair, fourth = 0xAA0003F3, 0xF9400400, 0xA9410A61, 0xF9401263
    # A newer handler reads x1 and x2 only, before validating the host
    # address. Writes of a request to saved x3 are not reads.
    check = (0xEB00211F, 0x54000048)  # cmp x8,x0,lsl #8; b.hi .+8
    second, call = 0xF9400A61, 0x94000002
    cases = (
        ("init_vm", (save, first, pair, fourth, call), 5),
        ("init_vcpu", (save, 0xA9408400, *check), 3),
        ("reclaim_dying_guest_page", (save, first, pair, 0x39408263, call), 5),
        ("host_iommu_alloc_domain", (save, first, second, call), 3),
        ("iommu_init", (save, first, fourth, call), 8),  # missing x2 and x3
        ("host_iommu_nested_cfg_sync", (save, first, pair ^ (1 << 5), call), 8),
        ("hyp_alloc_mgt_reclaim", (save, first, RET), 8),
        # ldp x8,x9,[x0,#8]; b to a local guard vs outside the body
        ("host_map_guest", (0xA940A408, 0x14000002), 3),
        ("host_donate_guest", (0xA940A408, 0x14000020), 8),
    )
    for elf, base in ((False, 0x273000), (True, 0xA30000)):
        bits, calls, targets = [], [], []
        for i, (service, reads, count) in enumerate(cases):
            handler, caller = 0x900 + 0x40 * i, 0x600 + 0x40 * i
            targets.append(handler)
            body = (BTI, *reads, 0xF9000E60, RET)
            bits.append((handler, "__kvm_nvhe_handle___pkvm_" + service, body))
            inputs = [0xD2800000 | (0x10 + r) << 5 | r for r in range(1, 8)]
            bits.append((caller, "private_" + service, (
                BTI, *inputs, 0x52800000 | (i + 1) << 5, 0x72B8C000, 0xD4000002, RET)))
            calls.append((caller, count))
        # Raw kallsyms bounds the last handler at the next symbol, not
        # at its RET. Give the out-of-range branch a real intervening entry.
        bits.append((targets[-1] + 0x40, "next_function", (BTI, RET)))
        # A caller sees the *wrapper's* inputs, not the HVC register bank.
        # Split the selector and HVC across blocks. Both services take X1/X2;
        # one wrapper reads the caller's X7 to populate X2.
        wrappers = []
        slot = next(i for i, (name, _, _) in enumerate(cases, 1)
                    if name == "host_iommu_alloc_domain")
        for i, last in enumerate((1, 7)):
            entry, wrapper = 0xC00 + i * 0x40, 0xD00 + i * 0x40
            name = f"relay_service_{i}"
            setup = [BTI, PUSH_LR]
            setup.extend(0xD2800000 | (0x20 + r) << 5 | r for r in range(8))
            invoke = branch(entry + 4 * len(setup), wrapper) | 1 << 31
            bits.append((entry, f"invoke_relay_{i}", (*setup, invoke, POP_LR, RET)))
            bits.append((wrapper, name, (
                BTI, 0xAA0003E2 | last << 16, 0xAA0003E1,  # mov x2,xN; mov x1,x0
                0x52800000 | slot << 5, 0x72B8C000, 0x14000002, NOP, 0xD4000002, RET)))
            wrappers.append((entry, wrapper, name, last + 1))
        symbols = [(pc, "T" + n, 4 * len(body)) for pc, n, body in bits]
        size = 8 * (len(targets) + 1)
        symbols += [(table, "d__kvm_nvhe_host_hcall", size), (table + size, "dend_table", 8)]
        data = make_image(start, version="6.12.0", extra_symbols=[(pc, n) for pc, n, _ in symbols])
        for pc, _, body in bits:
            struct.pack_into(f"<{len(body)}I", data, pc, *body)
        link = base if elf else 0xFFFF800012000000
        struct.pack_into(f"<{len(targets) + 1}Q", data, table, 0, *(link + pc for pc in targets))
        path = folder / ("handlers.elf" if elf else "handlers.Image")
        path.write_bytes(linked_elf(data, start, base, extra_symbols=[
            (n[1:], 0x12 if n[0] == "T" else 0x11, 1, pc, z)
            for pc, n, z in symbols]) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        for pc, width in calls:
            for text in kernel_sources(neverd, opts, base + pc, folder / "host-read.c"):
                assert "__builtin_trap" not in text and "hvc #0x0" in text, text
                check_smccc_registers(text, width)
                # Unlike an explicit move, the residual X0 alone is not a return.
                assert not re.search(r"(?m)^ +return .+;", text), text
        for entry, wrapper, name, arity in wrappers:
            for text in kernel_sources(neverd, opts, base + entry, folder / "relay.c"):
                assert "no recovered" not in text and "__builtin_trap" not in text, text
                call = re.search(rf"(?m)^ +.*\b(?:{name}|sub_{base + wrapper:X})\((.*)\);$", text)
                assert call and len(call[1].split(",")) == arity, text
                values = [int(x, 16) for x in re.findall(r"\b0x[\da-fA-F]+", call[1])]
                assert values == list(range(0x20, 0x20 + arity)), text


def check_kvm_call_context(neverd, folder):
    """A host dispatch table does not describe guest firmware calls."""
    start, handler, table = 0x2000, 0xB00, 0xC00
    hvc, smc = 0xD4000002, 0xD4000003
    # Slot 7 names a two-input private service. A guest uses the very
    # same immediate for MMIO_GUARD_MAP, with phys and prot in X1-X2.
    # Neither an unknown guest service nor a private SMC uses that table.
    cases = (
        ("ioremap_phys_range_hook", 7, hvc, 3),
        ("private_trace", 7, hvc, 2),
        ("private_smc", 7, smc, 8),
        ("iounmap_phys_range_hook", 12, hvc, 8),
        ("set_memory_decrypted", 3, smc, 4),
        ("pviommu_set_dev_pasid", 62, hvc, 7),
        ("sync_state", 4, hvc, 1),
        ("suspend_device", 5, hvc, 3),
        ("refill_pool", 9, hvc, 4),
        ("map_pages", 10, hvc, 7),
        ("version_dependent", 11, hvc, 8),
    )
    # Ordinals here are deliberately not those of any particular build.
    # The handler's context loads go through X0; the selector itself
    # occupies the first argument slot. init_vm changed ABI between kernels.
    handlers = (
        (4, "__pkvm_vcpu_sync_state", 1),
        (5, "__pkvm_host_hvc_pd", 3),
        (9, "__pkvm_hyp_alloc_mgt_refill", 4),
        (10, "__pkvm_host_iommu_map_pages", 7),
        (11, "__pkvm_init_vm", 3),
    )
    for elf, base in ((False, 0x351000), (True, 0x910000)):
        bits = [(handler, "__kvm_nvhe_handle___pkvm_enable_tracing",
                 (BTI, 0xF9400401, RET))]  # ldr x1, [x0, #8]
        targets = [handler] * 12
        for index, (slot, service, width) in enumerate(handlers, 1):
            pc = handler + index * 0x20
            reads = [0xF9400000 | reg << 10 | reg for reg in range(1, width)]
            bits.append((pc, "__kvm_nvhe_handle_" + service, (BTI, *reads, RET)))
            targets[slot - 1] = pc
        first_caller = len(bits)
        inputs = [0xD2800000 | (0x10 + i) << 5 | i for i in range(1, 8)]
        for i, (label, slot, op, _) in enumerate(cases):
            body = (BTI, *inputs, 0x52800000 | slot << 5, 0x72B8C000, op, RET)
            bits.append((0x600 + i * 0x40, label, body))
        symbols = [(pc, "T" + n, 4 * len(body)) for pc, n, body in bits]
        symbols += [(table, "d__kvm_nvhe_host_hcall", 104), (table + 104, "dend_table", 8)]
        data = make_image(start, version="6.12.0", extra_symbols=[(pc, n) for pc, n, _ in symbols],
                          symbol_prefixes=("Tioremap_", "Tiounmap_", "Tpviommu_", "Tset_memory_"))
        for pc, _, body in bits:
            struct.pack_into(f"<{len(body)}I", data, pc, *body)
        link = base if elf else 0xFFFF800012000000
        struct.pack_into("<13Q", data, table, 0, *(link + target for target in targets))
        path = folder / ("roles.elf" if elf else "roles.Image")
        path.write_bytes(linked_elf(data, start, base, extra_symbols=[
            (n[1:], 0x12 if n[0] == "T" else 0x11, 1, pc, size)
            for pc, n, size in symbols]) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        for (pc, _, _), (_, _, op, width) in zip(bits[first_caller:], cases, strict=True):
            for text in kernel_sources(neverd, opts, base + pc, folder / "roles.c"):
                assert "__builtin_trap" not in text, text
                assert ("hvc #0x0" if op == hvc else "smc #0x0") in text, text
                check_smccc_registers(text, width)


def check_relocated_type_comparison(neverd, folder):
    """An address comparison can select a tagged pointer without loading the type."""
    start, entry, obj = 0x1800, 0x640, 0x1A60
    for base in (0, 0x641000):
        for address in (True, False):
            path = folder / f"compare-{base}-{address}.Image"
            data = make_image(start, extra_symbols=[
                (entry, "Ttag_entry"), (obj, "dtype_node"), (obj + 16, "dnext_node")])
            # ADRP + ADD, or MOVZ + MOVK with exactly the same bits.
            target = base + obj
            setup = ((0xB0000009, 0x91000129 | (obj & 4095) << 10) if address else
                     (0xD2800009 | (target & 65535) << 5, 0xF2A00009 | (target >> 16) << 5))
            struct.pack_into("<8I", data, entry, BTI, 0xF9400008, *setup,
                             0xB27F000A, 0xEB09011F, 0x9A800140, RET)  # orr; cmp; csel
            path.write_bytes(data)
            opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
            for i, text in enumerate(kernel_sources(neverd, opts, base + entry, folder / "cmp.c")):
                assert "__builtin_trap" not in text, text
                assert "==" in text or "!=" in text, text
                if i == 0:
                    assert (f"&g_{target:X}_bytes[0]" in text) == address, text
                else:
                    assert ("original loaded image storage" in text) == address, text
                    if address:
                        assert f"0x{obj:X}ULL" in text, text


def check_lock_class_slots(neverd, folder):
    """A non-lockdep body may not read its name or class key."""
    caller, init = 0x640, 0x750
    bodies = [
        (caller, "freq_constraints_init", (
            BTI, PUSH_LR, 0x91004001, 0x9100A002,  # add x1,x0,#16; add x2,x0,#40
            branch(caller + 16, init) | 1 << 31, POP_LR, RET)),
        (init, "__init_rwsem", (BTI, 0xF900001F, RET)),  # str xzr,[x0]
    ]
    for opts, base in kernel_body_pairs(folder, "lock-class", bodies,
                                        symbol_prefixes=("Tfreq_constraints_", "T__init_rw")):
        for text in kernel_sources(neverd, opts, base + caller, folder / "lock-class.c"):
            assert "void freq_constraints_init(" in text, text
            assert "__builtin_trap" not in text, text
            call = next((line for line in text.split(") {", 1)[1].splitlines()
                         if "__init_rwsem(" in line), "")
            assert call.count(",") == 2 and "return " not in call and "=" not in call, text


def check_alternative_pointer_input(neverd, folder):
    # Both choices address memory through the same full-width operand.
    # The arithmetic in the control has no dereference.
    start, entry, repl = 0x1000, 0x640, 0x780
    for case in ("plain", "selected", "displaced", "integer", "narrow"):
        data = make_image(start, extra_symbols=[(entry, "Tread_member")])
        offset = 0xD38 if case in ("displaced", "integer") else 0
        # add x9, x0, #offset; ldar x8, [x9]; mov x0, x8; ret
        insn = 0xAA0903E8 if case == "integer" else 0xC8DFFD28
        add = 0x11000009 if case == "narrow" else 0x91000009
        struct.pack_into("<5I", data, entry, BTI, add | offset << 10,
                         insn, 0xAA0803E0, RET)
        if case in ("selected", "displaced", "narrow"):
            record = start + TABLE_OFFSET
            struct.pack_into("<I", data, repl, 0xF8BFC128)
            struct.pack_into("<iiHBB", data, record, entry + 8 - record,
                             repl - record - 4, 59, 4, 4)
        path = folder / f"pointer-{case}.Image"
        path.write_bytes(data)
        output = folder / "pointer.c"
        for mode in ("decompile", "fast-decompile"):
            subprocess.run([neverd, mode, str(path), "--loader=binary", "--processor=aarch64",
                            "--no-debug", f"--func={entry:#x}", "-o", str(output)], check=True)
            src = output.read_text()
            arg = re.search(r"\bread_member\(([^)]*)\)", src)
            pointer = case not in ("integer", "narrow")
            assert arg and ("*" in arg[1]) == pointer, (case, mode, src)
            if mode == "decompile":
                both = "ldar " in src and "ldapr " in src
                assert both == (case in ("selected", "displaced", "narrow")), src


def check_relocated_selected_load(neverd, folder):
    """A selected list head is both the backing of a load and its sentinel."""
    start, entry, repl = 0x1800, 0x640, 0x780
    first, second = 0x1A60, 0x1A70
    for acquire in (True, False):
        data = make_image(start, extra_symbols=[
            (entry, "Tselect_list"), (first, "dfirst_list"), (second, "dsecond_list"),
            (second + 16, "dafter_lists")])
        # Keep the two addresses in separate registers up to the CSEL.
        words = (BTI, 0xB0000009, 0x91000129 | (first & 4095) << 10,
                 0xB000000A, 0x9100014A | (second & 4095) << 10,
                 0x7100001F, 0x9A8A0129,  # cmp w0,#0; csel x9,x9,x10,eq
                 0xC8DFFD28 if acquire else 0xF9400128,
                 0xEB09011F, 0x1A9F17E0, RET)  # cmp x8,x9; cset w0,eq
        struct.pack_into(f"<{len(words)}I", data, entry, *words)
        if acquire:
            struct.pack_into("<I", data, repl, 0xF8BFC128)  # ldapr x8,[x9]
            record = start + TABLE_OFFSET
            struct.pack_into("<iiHBB", data, record, entry + 28 - record,
                             repl - record - 4, 59, 4, 4)
        path = folder / f"select-list-{acquire}.Image"
        path.write_bytes(data)
        opts = [str(path), "--loader=binary", "--processor=aarch64"]
        for i, text in enumerate(kernel_sources(neverd, opts, entry, folder / "select.c")):
            assert ("ldar " in text and "ldapr " in text) == acquire, text
            if i == 0:
                for address in (first, second):
                    assert re.search(rf"&g_{address:X}_bytes\[0\]", text), text
            else:
                assert "_Alignas(4096) extern uint8_t unk_0" in text, text


def check_relocated_acquire_load(neverd, folder):
    """LDAR and LDAPR must keep the backing object's original alignment."""
    start, entry, repl, obj = 0x1800, 0x640, 0x780, 0x1A60
    data = make_image(start, extra_symbols=[
        (entry, "Tload_entry"), (obj, "dload_slot"), (obj + 16, "dnext_slot")])
    struct.pack_into("<7I", data, entry, BTI, 0xB0000009, 0x91000129 | (obj & 4095) << 10,
                     0xC8DFFD28, 0xF940012B, 0x8B0B0100, RET)  # ldar x8,[x9]; ldr x11,[x9]; add
    struct.pack_into("<I", data, repl, 0xF8BFC128)  # ldapr x8,[x9]
    record = start + TABLE_OFFSET
    struct.pack_into("<iiHBB", data, record, entry + 12 - record, repl - record - 4, 59, 4, 4)
    path = folder / "aligned-load.Image"
    path.write_bytes(data)
    opts = [str(path), "--loader=binary", "--processor=aarch64"]
    for i, text in enumerate(kernel_sources(neverd, opts, entry, folder / "load.c")):
        assert "ldar " in text and "ldapr " in text, text
        if i == 0:
            assert re.search(rf"_Alignas\((?:8|16)\).*g_{obj:X}_bytes", text), text
        else:
            assert "_Alignas(4096) extern uint8_t unk_0" in text, text


def check_wakeup_irq_slots(neverd, folder):
    """A discarded list-insertion result is not the count returned by printk."""
    entry, log = 0x4C0, 0x620
    for case in ("discarded", "boolean", "receiver"):
        prefix = (0xB9400008, 0x340000A1) if case == "receiver" else (
            0x2A0003E1, 0x340000A0)  # mov w1,w0; cbz w0,done
        body = (
            BTI, PUSH_LR, *prefix,
            0x10000000 | ((BANNER_OFFSET - entry - 16) & 0x1FFFFC) << 3,  # adr x0,linux_banner
            branch(entry + 20, log) | 1 << 31,
            0x52800020 if case == "boolean" else NOP,  # mov w0,#1
            branch(entry + 28, entry + 32),
            POP_LR, RET,
        )
        bodies = [(entry, "add_sibling_node_sorted", body),
                  (log, "_printk", (BTI, 0x528000E0, RET))]
        for opts, base in kernel_body_pairs(folder, "wake-" + case, bodies,
                                            symbol_prefixes=("Tadd_sibling_", "T_print")):
            for text in kernel_sources(neverd, opts, base + entry, folder / "wake.c"):
                definition = re.search(r"^\w+ \w+\((.*)\) \{$", text, re.MULTILINE)
                assert definition, text
                assert "_printk(" in text, text
                if case == "discarded":
                    assert definition[0].startswith("void "), text
                    assert re.fullmatch(r"int32_t \w+", definition[1]), text
                    assert "__builtin_trap" not in text, text
                elif case == "boolean":
                    assert not definition[0].startswith("void "), text
                else:
                    assert "," in definition[1], text


def check_key_link_slots(neverd, folder):
    """Disabling notification cannot move the key and edit out of X1/X2."""
    caller, link, lock = 0x4C0, 0x5A0, 0x620
    for case in ("unused", "required", "conditional", "supplied"):
        before = (
            BTI, PUSH_LR, 0xA9BF53F3,  # stp x19,x20,[sp,#-16]!
            0xAA0003F3, 0xAA0103F4,  # mov x19,x0; mov x20,x1
            branch(caller + 20, lock) | 1 << 31,
            0xD2800AA0 if case == "supplied" else NOP,  # mov x0,#85
            0xAA1303E1, 0xAA1403E2,  # mov x1,x19; mov x2,x20
        )
        body = (*before, branch(caller + 4 * len(before), link) | 1 << 31,
                0xA8C153F3, 0x52800000, POP_LR, RET)
        notify = {
            "required": (0xF9000020,),  # str x0,[x1]
            "conditional": (0xB4000041, 0xF9000020),  # cbz x1,+8; str x0,[x1]
        }.get(case, ())
        bodies = [(caller, "key_use", body),
                  (link, "__key_link", (BTI, *notify, 0xF9000041, RET)),
                  (lock, "__rcu_read_lock", (BTI, 0x528000E0, RET))]
        for opts, base in kernel_body_pairs(folder, "key-" + case, bodies,
                                            symbol_prefixes=("T__key_", "T__rcu_")):
            for text in kernel_sources(neverd, opts, base + caller, folder / "link.c"):
                assert "void __key_link(key*, key*, assoc_array_edit**);" in text, text
                call = re.search(r"^ +__key_link\((.+)\);", text, re.MULTILINE)
                assert call, text
                first, second, last = call[1].rsplit(", ", 2)
                needs_value = case in ("required", "conditional")
                assert ("__builtin_trap" in text) == needs_value, (case, text)
                assert "arg0" in second and "arg1" in last, text
                if case == "supplied":
                    assert re.search(r"\b(?:85|0x55)\b", first), text
                elif case == "unused":
                    assert re.search(r"\b(?:0|NULL)\b", first), text
                else:
                    assert "__builtin_trap" in first, text


def check_kernel_status_calls(neverd, folder):
    """Do not forward an old x0 or reconstruct x1-x4 at a no-argument call."""
    caller, init, finish, irq, slots = 0x5C0, 0x630, 0x690, 0x720, 0x7A0
    bodies = [
        (caller, "kvm_arch_init", (
            BTI, PUSH_LR, 0xB4000060,  # cbz x0,slots
            branch(caller + 12, init) | 1 << 31,
            0x35000080,  # cbnz w0,return
            branch(caller + 20, slots) | 1 << 31,
            0x35000040,  # cbnz w0,return
            branch(caller + 28, finish) | 1 << 31, POP_LR, RET)),
        (init, "init_hyp_mode", (BTI, 0x528000E0, RET)),
        (finish, "finalize_hyp_mode", (BTI, 0x12800040, RET)),
        (irq, "irq_modify_status", (BTI, 0x8A220029, RET)),
        (slots, "kvm_init_vector_slots", (BTI, 0x52800020, RET)),
    ]
    for opts, base in kernel_body_pairs(
            folder, "status", bodies, version="5.15.0",
            symbol_prefixes=("Tkvm_arch_", "Tfinalize_hyp_", "Tirq_modify_")):
        for text in kernel_sources(neverd, opts, base + caller, folder / "status.c"):
            assert "__builtin_trap" not in text, text
            assert "int32_t kvm_arch_init(void* opaque)" in text, text
            call = text.split(") {", 1)[1]
            assert "init_hyp_mode()" in call and "finalize_hyp_mode()" in call, text
            assert "kvm_init_vector_slots()" in call, text
        for text in kernel_sources(neverd, opts, base + irq, folder / "status.c"):
            assert "void irq_modify_status(uint32_t irq, uint64_t clr, uint64_t set)" in text, text


def check_hyp_exec_mapping(neverd, folder):
    """Only the physical address, size and output slot cross this C call."""
    caller, callee = 0x580, 0x6A0
    bodies = [
        (caller, "kvm_init_vector_slots", (
            BTI, PUSH_LR, 0xD10043FF,  # sub sp,sp,#16
            0xD2800820, 0xD2800E01, 0x910023E2,  # mov x0,#65; mov x1,#112; add x2,sp,#8
            branch(caller + 24, callee) | 1 << 31,
            0x910043FF, POP_LR, RET)),
        (callee, "create_hyp_exec_mappings", (
            BTI, 0xF9000040, 0xF100003F, 0x1A9F17E0, RET)),  # str x0,[x2]; cmp x1,#0; cset w0,eq
        (0x720, "create_hyp_io_mappings", (
            BTI, 0xF9000040, 0xF9000061, 0x2A1F03E0, RET)),  # str x0,[x2]; str x1,[x3]; mov w0,wzr
        (0x7A0, "__create_hyp_private_mapping", (
            BTI, 0xF9000043, 0x2A0303E0, RET)),  # str x3,[x2]; mov w0,w3
    ]
    for opts, base in kernel_body_pairs(folder, "exec-map", bodies, version="6.6.0",
                                        symbol_prefixes=("Tkvm_init_", "Tcreate_hyp_")):
        for text in kernel_sources(neverd, opts, base + caller, folder / "exec-map.c"):
            assert "__builtin_trap" not in text, text
            call = next((line for line in text.split(") {", 1)[1].splitlines()
                         if "create_hyp_exec_mappings(" in line), "")
            assert call.count(",") == 2 and "&" in call, text
            assert re.search(r"\b(?:65|0x41)\b", call) and re.search(r"\b(?:112|0x70)\b", call), text
        for text in kernel_sources(neverd, opts, base + callee, folder / "exec-map.c"):
            assert "int32_t create_hyp_exec_mappings(uint64_t phys_addr, uint64_t size, void** haddr)" in text, text
        for (addr, name, _), suffix in zip(
                bodies[2:], ("void** kaddr, void** haddr", "uint64_t* haddr, uint64_t prot")):
            for text in kernel_sources(neverd, opts, base + addr, folder / "exec-map.c"):
                assert f"int32_t {name}(uint64_t phys_addr, uint64_t size, {suffix})" in text, text
                assert "__builtin_trap" not in text, text


def check_mgmt_stack_slots(neverd, folder):
    """A halfword, pointer and byte precede the optional full timestamp."""
    callee, caller = 0x480, 0x540
    for version, instant in (("5.10.0", False), ("6.1.0", True)):
        reads = (0x794003E8, 0xF94007E9, 0x394043EA)  # ldrh; ldr; ldrb
        writes = (0x790003E8, 0xF90007E9, 0x390043EA)
        if instant:
            reads += (0xF9400FEB,)  # ldr x11,[sp,#24]
            writes += (0xF9000FEB,)
        before = (BTI, PUSH_LR, 0xD10083FF,  # sub sp,sp,#32
                  *(0x52800000 | (i + 16) << 5 | i for i in range(1, 12)),
                  *writes)
        body = (*before, branch(caller + 4 * len(before), callee) | 1 << 31,
                0x910083FF, POP_LR, RET)
        bodies = [(callee, "mgmt_device_found", (BTI, *reads, RET)),
                  (caller, "report_found", body)]
        for opts, base in kernel_body_pairs(folder, "mgmt-" + version, bodies,
                                            version=version, symbol_prefixes=("Tmgmt_",)):
            for text in kernel_sources(neverd, opts, base + caller, folder / "report.c"):
                assert "__builtin_trap" not in text, text
                assert "void mgmt_device_found(" in text, text
                suffix = "uint16_t, uint8_t*, uint8_t" + (", uint64_t" if instant else "")
                assert suffix + ");" in text, text
                call = text.split(") {", 1)[1]
                args = re.search(r"mgmt_device_found\(([^;]+)\);", call)
                assert args and len(args[1].split(", ")) == 11 + instant, text


def check_tproxy_words(neverd, folder):
    """Forward W2 across two joins and keep the word following a stack pointer."""
    caller, target = 0x500, 0x680
    before = (
        BTI, PUSH_LR, 0xD10043FF,
        0x0B020028, 0x34000048, 0x11001042,  # add w8,w1,w2; cbz w8,+8; add w2,w2,#4
        0x53003CA8, 0x34000048, 0x11001042,  # uxth w8,w5; cbz w8,+8; add w2,w2,#4
        0xF90003E6, 0x52800268, 0xB9000BE8,  # [sp] = x6; [sp+8] = w8 = 19
        0x2A0503E7, 0x52800226, 0xAA0403E5, 0xAA0003E4,
        0xAA0303E0, 0x2A0103E3, 0xAA0403E1,
    )
    call = branch(caller + 4 * len(before), target) | 1 << 31
    body = (*before, call, 0x910043FF, POP_LR, RET)
    callee = (BTI, 0xF94003E8, 0xB9400BE9, 0x0B020129, 0x8B090100, RET)
    bodies = [(caller, "nf_tproxy_handle_time_wait6", body),
              (target, "nf_tproxy_get_sock_v6", callee)]
    for opts, base in kernel_body_pairs(folder, "tproxy", bodies, symbol_prefixes=("Tnf_tproxy_",)):
        for text in kernel_sources(neverd, opts, base + caller, folder / "tproxy.c"):
            assert "__builtin_trap" not in text and "bad source call" not in text, text
            assert "int32_t thoff" in text, text
            assert ("nf_tproxy_get_sock_v6(net*, sk_buff*, int32_t, uint8_t, "
                    "in6_addr*, in6_addr*, uint32_t, uint32_t, net_device*, uint32_t);") in text, text
            call = re.search(r"(?m)^ +.*\bnf_tproxy_get_sock_v6\(([^;]+)\);", text)
            assert call and len(call[1].split(", ")) == 10, text
            assert "thoff" in text.split(") {", 1)[1] and "0x13" in call[1].split(", ")[-1], text
        # A caller-only declaration and a separately inferred definition used
        # to disagree: combined HighC then replaced the call with a zero.
        out = folder / "tproxy-pair.c"
        subprocess.run([neverd, "decompile", *opts, f"--func={base + caller:#x}",
                        "--callees", "-o", str(out)], check=True)
        text = out.read_text()
        assert "__builtin_trap" not in text and "bad source call" not in text, text
        assert re.search(r"(?m)^ +.*\bnf_tproxy_get_sock_v6\(", text), text
        assert "uint32_t sport, uint32_t dport" in text, text


def check_listener_words(neverd, folder):
    """Only this build's unique BTF layout decides whether hashinfo occupies X1."""
    caller, target = 0x500, 0x680
    layouts = ("v4", "v6-hash", "established-v4", "established-v6-hash")
    for case in (*layouts, "wrong-width", "wrong-net", "wrong-skb",
                 "wrong-port", "wrong-result", "duplicate", "absent"):
        ipv6 = "v6" in case
        listener = not case.startswith("established")
        if listener:
            name = "inet6_lookup_listener" if ipv6 else "__inet_lookup_listener"
        else:
            name = "__inet6_lookup_established" if ipv6 else "__inet_lookup_established"
        strings = bytearray(b"\0")

        def string(value):
            at = len(strings)
            strings.extend(value.encode() + b"\0")
            return at

        # Give every pointer its record identity. All four layouts use
        # the same banner; identical widths do not prove the same type.
        types = []
        for record, ident in zip(("net", "sock", "sk_buff", "inet_hashinfo", "in6_addr"),
                                 (1, 3, 5, 7, 9)):
            types.extend([string(record), 4 << 24, 8, 0, 2 << 24, ident])
        net, sock, skb, table, addr6 = 2, 4, 6, 8, 10
        types.extend([string("int"), 1 << 24, 4, 0x01000020,
                      string("u16"), 1 << 24, 2, 16])
        word, port = 11, 12
        addr = addr6 if ipv6 else word
        args = [sock if case == "wrong-net" else net]
        if case.endswith("-hash"):
            args.append(table)
        if listener:
            args.extend([net if case == "wrong-skb" else skb, word])
        args.extend([addr6 if case == "wrong-width" else addr,
                     word if case == "wrong-port" else port, addr, port, word, word])
        types.extend([0, 13 << 24 | len(args), net if case == "wrong-result" else sock])
        for arg in args:
            types.extend([0, arg])
        types.extend([string(name), 12 << 24 | 1, 13] * (2 if case == "duplicate" else 1))
        payload = struct.pack(f"<{len(types)}I", *types)
        btf = (struct.pack("<HBB5I", 0xEB9F, 1, 0, 24, 0, len(payload),
                           len(payload), len(strings)) + payload + strings)
        # Preserve X3 on one path and replace W3 on the other. V4 needs
        # only the original W3. The hashinfo variant also consumes [sp+8].
        before = (BTI, PUSH_LR, 0xD10043FF, 0x34000043, 0x11001063,
                  0x34000042, 0x11001063,
                  0x52800248, 0xB90003E8, 0x52800269, 0xB9000BE9,
                  0x52800207, 0x528001E6, 0x528001C5, 0x528001A4, 0x52800182)
        call = branch(caller + 4 * len(before), target) | 1 << 31
        bodies = [(caller, "listener_use", (*before, call, 0x910043FF, POP_LR, RET)),
                  (target, name, (BTI, 0x2A0303E8, 0x8B080000, RET))]
        for opts, base in kernel_body_pairs(folder, "lookup-" + case, bodies,
                                            symbol_prefixes=("Tinet6_", "T__inet_"),
                                            btf=b"" if case == "absent" else btf):
            for text in kernel_sources(neverd, opts, base + caller, folder / "lookup.c"):
                assert name in text, text
                if case not in layouts:
                    assert name + "(net*" not in text, text
                    continue
                assert "__builtin_trap" not in text and "bad source call" not in text, text
                assert (name + "(net*, " + ("inet_hashinfo*, " if ipv6 else "") +
                        ("sk_buff*, int32_t, " if listener else "") +
                        ("in6_addr*" if ipv6 else "uint32_t")) in text, text
                call = re.search(rf"(?m)^ +.*\b{name}\(([^;]+)\);", text)
                assert call and len(call[1].split(", ")) == len(args), text
                assert ("0x12" in call[1]) == (len(args) >= 9), text
                assert ("0x13" in call[1]) == (len(args) >= 10), text


def check_gtf_stack_words(neverd, folder):
    """Two int parameters after x7 leave two independent padding holes."""
    dest, caller = 0x580, 0x6C0
    # Consume both low words and use the result in the pointer calculation.
    callee = (BTI, 0xB94003E8, 0xB9400BE9, 0x0B090108, 0x8B080000, RET)
    before = (
        BTI, PUSH_LR, 0xD10043FF,  # sub sp,sp,#16
        *(0x52800000 | (i + 10 if i != 4 else 1) << 5 | i for i in range(1, 10)),
        0xB9000BE9, 0xB90003E8,  # str w9,[sp,#8]; str w8,[sp]
    )
    body = (*before, branch(caller + 4 * len(before), dest) | 1 << 31,
            0x910043FF, POP_LR, RET)
    bodies = [(dest, "drm_gtf_mode_complex", callee), (caller, "gtf_test", body)]
    for opts, base in kernel_body_pairs(folder, "gtf", bodies,
                                        symbol_prefixes=("Tdrm_gtf_",)):
        for text in kernel_sources(neverd, opts, base + caller, folder / "gtf.c"):
            assert "__builtin_trap" not in text, text
            assert "drm_gtf_mode_complex(drm_device*, " + ", ".join(
                ["int32_t"] * 3 + ["uint8_t"] + ["int32_t"] * 5) + ");" in text, text
            call = text.split(") {", 1)[1]
            args = re.search(r"drm_gtf_mode_complex\(([^;]+)\);", call)
            assert args and len(args[1].split(", ")) == 10, text
            assert re.search(r"\b0x12\b[^,]*, [^,]*\b0x13\b", args[1]), text
        for text in kernel_sources(neverd, opts, base + dest, folder / "gtf-callee.c"):
            assert "__builtin_trap" not in text, text
            assert "int32_t GTF_K, int32_t GTF_2J)" in text, text


def check_unused_pointer_result_slot(neverd, folder):
    """X0 is both the first argument and the implicit pointer result."""
    caller, target, lock = 0x410, 0x570, 0x620
    for case in ("unused", "preserved", "read", "supplied"):
        # cbz w1,+12; ldr w0,[sp]; ret; ...; ret. The second return
        # must also replace X0 without reading any of its incoming bits.
        second = {"preserved": RET, "read": 0x91002000}.get(case, 0xB9400BE0)
        callee = (BTI, 0x34000061, 0xB94003E0, RET, second, RET)
        before = (BTI, PUSH_LR, 0xD10043FF,
                  branch(caller + 12, lock) | 1 << 31,
                  0xD2800AA0 if case == "supplied" else NOP,
                  *(0x52800000 | (i + 10 if i != 4 else 1) << 5 | i for i in range(1, 10)),
                  0xB9000BE9, 0xB90003E8)
        call = branch(caller + 4 * len(before), target) | 1 << 31
        bodies = [(caller, "mode_use", (*before, call, 0x910043FF, POP_LR, RET)),
                  (target, "drm_gtf_mode_complex", callee),
                  (lock, "__rcu_read_lock", (BTI, 0x528000E0, RET))]
        for opts, base in kernel_body_pairs(folder, "dev-" + case, bodies):
            for text in kernel_sources(neverd, opts, base + caller, folder / "dev.c"):
                assert "bad source call" not in text, text
                match = re.search(r"(?m)^ +.*\bdrm_gtf_mode_complex\(([^;]+)\);", text)
                assert match and re.search(r"\b0x12\b[^,]*, [^,]*\b0x13\b", match[1]), text
                if case == "unused":
                    assert "__builtin_trap" not in text, text
                    assert re.search(r"\b(?:0|NULL)\b", match[1].split(",")[0]), text
                elif case == "supplied":
                    assert "0x55" in match[1].split(",")[0], text
                else:
                    assert "__builtin_trap" in text, text


def check_signed_stack_arguments(neverd, folder):
    """Entry SP is a PAC modifier, not an escaped address of the ninth input."""
    dest, caller = 0x480, 0x5C0
    # Push a signed LR and read the two W slots relative to the saved FP.
    # A real store through the ninth slot must still be observed.
    for store in (False, True):
        save = (PACIASP, PUSH_SCS, PUSH_LR, 0x910003FD)
        update = (0xB90013A1,) if store else ()  # str w1,[x29,#16]
        callee = (*save, *update, 0xB94013A8, 0xB9401BA9, 0x0B090108,
                  0x8B080000, POP_LR, POP_SCS, AUTIASP, RET)
        before = (BTI, PUSH_LR, 0xD10043FF,
                  *(0x52800000 | (i + 10 if i != 4 else 1) << 5 | i for i in range(1, 10)),
                  0xB9000BE9, 0xB90003E8)
        body = (*before, branch(caller + 4 * len(before), dest) | 1 << 31,
                0x910043FF, POP_LR, RET)
        bodies = [(dest, "drm_gtf_mode_complex", callee), (caller, "gtf_sign", body)]
        for opts, base in kernel_body_pairs(folder, "signed-gtf", bodies):
            for text in kernel_sources(neverd, opts, base + dest, folder / "signed.c"):
                assert "__builtin_trap" not in text and "bad source call" not in text, text
                if not store:
                    assert "int32_t GTF_K, int32_t GTF_2J)" in text, text
                else:
                    assert "arg1" in text.split(") {", 1)[1] or "hdisplay" in text.split(") {", 1)[1], text
            if not store:
                out = folder / "joint-gtf.c"
                subprocess.run([neverd, "decompile", *opts, f"--func={base + caller:#x}",
                                "--callees", "-o", str(out)], check=True)
                text = out.read_text()
                assert "bad source call" not in text and "__builtin_trap" not in text, text
                assert "int32_t GTF_K, int32_t GTF_2J)" in text, text
                assert re.search(r"(?m)^ +.*\bdrm_gtf_mode_complex\([^;]+\);", text), text


def check_loop_call_entry(neverd, folder):
    """A loop carries w1 after the call, but the first trip forwards the incoming x1."""
    caller, step = 0x480, 0x580
    body = [
        0xA9BE7BFD, 0xF9000BF3, 0x910003FD, 0xAA0003F3,
        0x52800028, 0xB9001FA8,                         # depth = 1
        0x910073A2, 0xAA1303E0,                         # x2 = &depth; x0 = base
        branch(caller + 32, step) | 1 << 31,
        0x2A0003E1, 0x12800000, 0x37F800C1,             # w1 = w0; reject negative
        0xB9401FA8, 0x7100051F, 0x5400006B,
        0x2A0103E0, 0x54FFFECC,                         # repeat with w1 if depth > 1
        0xF9400BF3, 0xA8C27BFD, RET,
    ]
    # Same backedge, but the first trip explicitly supplies w1.
    seeded = caller + 0x80
    local = [*body[:6], 0x528000A1, *body[6:]]
    local[9] = branch(seeded + 36, step) | 1 << 31
    # A prior ordinary call breaks entry provenance, even when the loop
    # has the same outgoing argument setup and the same backedge.
    killed, clobber = 0x600, 0x680
    stale = [*body[:6], branch(killed + 24, clobber) | 1 << 31, *body[6:]]
    stale[9] = branch(killed + 36, step) | 1 << 31
    bodies = (
        (caller, "walk_branch", body), (seeded, "walk_seeded", local),
        (step, "advance_branch", (0xB9400008, 0x0B010100, 0xB9000040, RET)),
        (killed, "walk_after_call", stale),
        (clobber, "change_scratch", (0xD2800041, 0xD2800060, RET)),
    )
    for opts, base in kernel_body_pairs(folder, "loop-call-entry", bodies):
        for entry, arity in ((caller, 2), (seeded, 1), (killed, 1)):
            for text in kernel_sources(neverd, opts, base + entry, folder / "loop-call.c"):
                assert ("__builtin_trap" in text) == (entry == killed), text
                signature = re.search(r"(?m)^u?int(?:32|64)_t \w+\(([^()]*)\) \{", text)
                assert signature and len(signature[1].split(",")) == arity, text
                code = text[signature.end():]
                assert re.search(r"(?:advance_branch|sub_[\dA-Fa-f]+)\([^;\n]+,[^;\n]+,", code), text
                assert re.search(r"\b(?:while|for|goto)\b", code), text
                if entry == caller:
                    assert re.search(r"\barg_?1\b", code), text


def check_kernel_word_views(neverd, folder):
    """The same X1 is tested as a pointer, then forwarded as W1 on the null edge."""
    caller, init = 0x440, 0x580
    body = (BTI, 0xB50000C1, PUSH_LR, 0x910003E0,  # cbnz x1, use; mov x0,sp
            branch(caller + 16, init) | 1 << 31, POP_LR, RET,
            0xF9000001, RET)  # use: str x1,[x0]
    bodies = [(caller, "use_ctx", body), (init, "drm_modeset_acquire_init", (BTI, RET))]
    for opts, base in kernel_body_pairs(folder, "word-view", bodies):
        for text in kernel_sources(neverd, opts, base + caller, folder / "word-view.c"):
            assert "bad source call" not in text and "__builtin_trap" not in text, text
            assert re.search(r"(?m)^ +drm_modeset_acquire_init\([^;]+, [^;]+\);", text), text


def check_split_word_forwarding(neverd, folder):
    """Two entry views are not successive writes to the argument register."""
    caller, init, use = 0x440, 0x580, 0x600
    for narrow in (False, True):
        # The non-null edge passes X1 unchanged unless MOV W1,W1 really
        # clears its high half. The null edge only consumes the W1 flags.
        clear = (0x2A0103E1,) if narrow else ()
        setup = (0xA9BF53F3, 0xAA0103F3, 0x91008000, *clear)
        at = caller + 4 * (3 + len(setup))
        nonnull = (*setup, branch(at, use) | 1 << 31,
                   0xF9000260, 0xA8C153F3, POP_LR, RET)
        test = 0xB4000001 | (len(nonnull) + 1) << 5  # cbz x1, null
        before = (BTI, PUSH_LR, test, *nonnull, 0xD10103FF, 0x910003E0)
        body = (*before, branch(caller + 4 * len(before), init) | 1 << 31,
                0x910103FF, 0x52800000, POP_LR, RET)
        bodies = [(caller, "use_ctx", body),
                  (init, "drm_modeset_acquire_init", (BTI, RET)),
                  (use, "use_pointer", (BTI, 0xF9400028, 0x8B080000, RET))]
        for opts, base in kernel_body_pairs(folder, "split-word", bodies):
            for text in kernel_sources(neverd, opts, base + caller, folder / "split.c"):
                assert "bad source call" not in text and "__builtin_trap" not in text, text
                assert re.search(r"(?m)^ +drm_modeset_acquire_init\([^;]+, [^;]+\);", text), text
                call = re.search(rf" = (?:use_pointer|sub_{base + use:X})\([^,]+, ([^;]+)\);", text)
                assert call and ("uint32_t" in call[1]) == narrow, text
                if not narrow:
                    assert "arg1" in call[1], text


def check_local_hook_names(neverd, folder):
    """Omitted static inline functions can have a shared kallsyms spelling."""
    caller, first, second = 0x400, 0x500, 0x600
    body = (BTI, PUSH_LR, branch(caller + 8, first) | 1 << 31,
            branch(caller + 12, second) | 1 << 31, POP_LR, RET)
    bodies = [(caller, "use_hooks", body), (first, "local_bh_enable", (BTI, RET)),
              (second, "local_bh_enable", (BTI, RET))]
    for opts, base in kernel_body_pairs(folder, "local-hooks", bodies):
        for text in kernel_sources(neverd, opts, base + caller, folder / "local-hooks.c"):
            assert "bad source call" not in text and "__builtin_trap" not in text, text
            calls = re.findall(r"(?m)^ +(local_bh_enable\w*)\(\);", text)
            assert len(calls) == 2 and calls[0] != calls[1], text


def check_frame_consumers(neverd, folder):
    """A context passed to the final helper is not an integer return."""
    fini, work = 0x600, 0x640
    bodies = [
        (fini, "drm_modeset_acquire_fini", (BTI, RET)),
        (work, "drm_self_refresh_helper_entry_work",
         (BTI, PUSH_LR, 0xD10083FF, 0x910023E0,  # sub sp,sp,#32; add x0,sp,#8
          branch(work + 16, fini) | 1 << 31, 0x910083FF, POP_LR, RET)),
    ]
    prototypes = {
        "drm_modeset_acquire_fini": ["drm_modeset_acquire_ctx*"],
        "drm_self_refresh_helper_entry_work": ["work_struct*"],
        "drm_modeset_acquire_init": ["drm_modeset_acquire_ctx*", "uint32_t"],
        "drm_modeset_drop_locks": ["drm_modeset_acquire_ctx*"],
        "f2fs_handle_step_decompress": ["bio_post_read_ctx*", "uint32_t"],
        "__filemap_remove_folio": ["folio*", "void*"],
        "__pi___parse_cmdline": ["char*", "uint32_t"],
    }
    names = [*list(prototypes)[2:], "__parse_cmdline", "f2fs_handle_step_decompress_extra"]
    bodies.extend((0x700 + i * 32, name, (BTI, 0xD28000E0, RET))
                  for i, name in enumerate(names))
    for opts, base in kernel_body_pairs(folder, "frames", bodies,
                                        symbol_prefixes=("Tf2fs_handle", "Tdrm_modeset_")):
        for pc, name, _ in bodies:
            for text in kernel_sources(neverd, opts, base + pc, folder / "frames.c"):
                assert "__builtin_trap" not in text, text
                if name not in prototypes:
                    assert "return 7;" in text, text
                    continue
                # The allocator may rename a parameter that shadows a typedef.
                decl = re.search(rf"^void {name}\(([^)]*)\) \{{", text, re.M)
                assert decl, text
                types = [arg.rsplit(" ", 1)[0] for arg in decl[1].split(", ")]
                assert types == prototypes[name], text
                assert "return " not in text, text
                if pc == work:
                    call = text.split(") {", 1)[1]
                    assert re.search(r"drm_modeset_acquire_fini\([^;]+\);", call), text


def check_user_string_calls(neverd, folder):
    """Keep the public wrapper ABI separate from similar private routines."""
    bodies = []
    for i, name in enumerate(("pkvm_host_set_stage2_memattr", "__kvm_nvhe___pkvm_host_set_stage2_memattr",
                              "iomap_finish_ioends", "iomap_finish_ioend")):
        bodies.append((0xA00 + i * 32, name, (BTI, 0x8B010000, RET)))
    for i, name in enumerate(("strnlen_user", "strncpy_from_user")):
        dest = 0xB00 + i * 64
        pc = dest + 16
        bodies.append((dest, name, (BTI, (0xAA0103E0, 0xAA0203E0)[i], RET)))
        bodies.append((pc, name + "_nofault", (BTI, PUSH_LR, 0xD50330FF,
                                               branch(pc + 12, dest) | 1 << 31, POP_LR, RET)))
    # Do not let a single-letter dictionary token admit an otherwise
    # unrecognized routine. Real images group different lengths of prefix.
    prefixes = ("Tpkvm_host_", "Tiomap_finish_", "Tstrncpy_", "Tstrnlen_user")
    for opts, base in kernel_body_pairs(folder, "wrappers", bodies, symbol_prefixes=prefixes):
        for pc, name, _ in bodies:
            for text in kernel_sources(neverd, opts, base + pc, folder / "wrappers.c"):
                assert "__builtin_trap" not in text, text
                if name.startswith("str"):
                    args = "void* src, int64_t count"
                    if name.startswith("strncpy"):
                        args = "void* dest, " + args
                    assert f"int64_t {name}({args}) {{" in text, text
                    if name.endswith("_nofault"):
                        call = text.split("return ", 1)[1]
                        assert name.removesuffix("_nofault") + "(" in call, text
                        expected = ["src", "count"] if name.startswith("strnlen") else ["dest", "src", "count"]
                        assert re.findall(r"\b(?:dest|src|count)\b", call) == expected, text
                elif name == "pkvm_host_set_stage2_memattr":
                    assert f"void {name}(uint64_t addr, uint64_t force_nc)" in text, text
                elif name == "iomap_finish_ioends":
                    assert f"void {name}(iomap_ioend* ioend, int32_t error)" in text, text
                else:
                    assert "return " in text and "return;" not in text, text


def check_kernel_absolute_zero(neverd, folder):
    """An explicit access at address zero is a machine operation, not C UB."""
    # MOV X8, XZR; LDR W0, [X8] or STR W0, [X8].  The other arms still
    # dereference X0 and store the literal zero via an ordinary pointer.
    bodies = [
        (0x700, "read_zero", (BTI, 0xAA1F03E8, 0xB9400100, RET)),
        (0x780, "write_zero", (BTI, 0xAA1F03E8, 0xB9000100, RET)),
        (0x800, "write_through", (BTI, 0xB900001F, RET)),
        (0x880, "read_through", (BTI, 0xB9400000, RET)),
        # LDAR W0,[X8] and STLR W0,[X8] use the ordered access path.
        (0x900, "acquire_zero", (BTI, 0xAA1F03E8, 0x88DFFD00, RET)),
        (0x980, "release_zero", (BTI, 0xAA1F03E8, 0x889FFD00, RET)),
    ]
    for opts, base in kernel_body_pairs(folder, "absolute-zero", bodies):
        for pc, name, _ in bodies:
            for text in kernel_sources(neverd, opts, base + pc, folder / "zero.c"):
                assert "__builtin_trap" not in text and "__builtin_unreachable" not in text, text
                assert text.count("(volatile uintptr_t[]){0}") == int(name.endswith("_zero")), text
                if name in ("acquire_zero", "release_zero"):
                    assert ("__ATOMIC_ACQUIRE" if name == "acquire_zero" else "__ATOMIC_RELEASE") in text, text
                    continue
                access = re.search(r"\*\((?:u?int32_t)( volatile)? \*\)", text)
                assert access and bool(access[1]) == name.endswith("_zero"), text
                if name.startswith("write_"):
                    assert "=" in text[access.end():].split(";", 1)[0], text


def check_discarded_reads(neverd, folder):
    """XZR discards a value, not the fault or access at this program point."""
    seven = 0xD28000E0
    bodies = [
        # TBZ W1, #0, skip; LDR XZR,[X0]; skip: LDR W0,[X0,#8].
        (0x700, "conditional_read", (BTI, 0x36000041, 0xF940001F, 0xB9400800, RET)),
        # LDRB, LDRSH and LDURSW must use the memory width, not the GPR size.
        (0x740, "widths", (BTI, 0x39401C1F, 0x79C0181F, 0xB89FC01F, seven, RET)),
        (0x780, "pair_left", (BTI, 0xA940001F, RET)),  # LDP XZR,X0,[X0]
        (0x7C0, "pair_right", (BTI, 0xA9407C02, 0xAA0203E0, RET)),
        (0x800, "post_index", (BTI, 0xF840841F, RET)),  # LDR XZR,[X0],#8
        (0x840, "dead_temp", (BTI, 0xF9400002, seven, RET)),  # ordinary X2
        (0x880, "repeated", (BTI, 0xF940001F, 0xF940001F, 0xF9000001,
                            0xF940001F, seven, RET)),
    ]
    for opts, base in kernel_body_pairs(folder, "discard", bodies):
        for pc, name, _ in bodies:
            for text in kernel_sources(neverd, opts, base + pc, folder / "discard.c"):
                assert "__builtin_trap" not in text and "__atomic" not in text, text
                reads = [line for line in text.splitlines() if "volatile" in line]
                if name == "dead_temp":
                    assert not reads, text
                    continue
                widths = [int(re.search(r"u?int(\d+)_t", line)[1]) for line in reads]
                if name == "widths":
                    assert widths == [8, 16, 32], text
                elif name == "repeated":
                    assert widths == [64] * 3, text
                    before, store, after = text.partition(" = arg1;")
                    assert store and before.count("volatile") == 2 and after.count("volatile") == 1, text
                else:
                    assert widths == [64], text
                    if name == "conditional_read":
                        assert text.index("if (") < text.index(reads[0]) < text.index("return "), text
                    elif name == "post_index":
                        assert re.search(r"return [^;]*\+ 8\)?;", text), text


def check_counter_dependency(neverd, folder):
    """A self-XOR can carry an ordering dependency, even if the sum is SP."""
    eor, add, read = 0xCA000009, 0x8B2963E9, 0xF940013F
    bodies = [
        # MRS X9,CNTVCT_EL0. X9 is both the dependency and the scratch.
        (0x700, "counter_alias", (BTI, 0xD53BE049, 0xCA090129, add, read, 0xD28000E0, RET)),
        # The store still needs the ADD's result, and CBZ skips the whole sequence.
        (0x740, "conditional_sp", (BTI, 0xB40000A0, eor, add, read, 0xF9000029,
                                   0x91001C00, RET)),
        # The XOR does not dominate the ADD, or the read uses a different base.
        (0x780, "skip_xor", (BTI, 0xAA0103E9, 0xB4000040, eor, add, read, 0x91001C00, RET)),
        (0x7C0, "other_base", (BTI, eor, add, 0xF940003F, 0x91001C00, RET)),
        # ADDS also defines flags. SUB has the same operand count as ADD.
        (0x800, "flags", (BTI, eor, 0xAB2963E9, read, 0x91001C00, RET)),
        (0x840, "sub_sp", (BTI, eor, 0xCB2963E9, read, 0x91001C00, RET)),
    ]
    for opts, base in kernel_body_pairs(folder, "counter", bodies):
        for pc, name, _ in bodies:
            for text in kernel_sources(neverd, opts, base + pc, folder / "counter.c"):
                assert "__builtin_trap" not in text and "volatile" in text, text
                if name in ("skip_xor", "other_base", "flags", "sub_sp"):
                    assert "ldr xzr" not in text, text
                    continue
                assert text.count("ldr xzr") == 1 and "eor " in text and ", sp, " in text, text
                asm = text.index("eor ")
                if name == "counter_alias":
                    assert text.index("cntvct_el0") < asm, text
                else:
                    store = re.search(r"\*\([^;\n]+\*\)arg1\s*=", text[asm:])
                    assert text.index("if (") < asm and store, text


def check_kernel_publications(neverd, folder):
    """A phase, return or version change must not leak a scratch register."""
    rcu = ("__rcu_read_lock", "__rcu_read_unlock", "bpf_rcu_read_lock",
           "bpf_rcu_read_unlock")
    hyp = "__kvm_nvhe_kvm_iommu_host_stage2_idmap"
    page = ["page*", "uint32_t"]
    cases = (
        ("5.9.0", {"__free_pages_ok": page}),
        ("5.10.0", {"__free_pages_ok": [*page, "int32_t"]}),
        ("5.13.0", {"free_unref_page": page[:1]}),
        ("5.14.0", {"free_unref_page": page}),
        ("6.6.0", {hyp: ["uint64_t"] * 3}),
        ("6.10.0", {"__free_pages_core": page}),
        ("6.11.0", {"__free_pages_core": [*page, "uint32_t"]}),
        ("6.12.0", {hyp: ["uint64_t"] * 3}),
        ("6.18.0", {**dict.fromkeys(rcu, []), "__free_pages": page,
                    "__free_frozen_pages": [*page, "int32_t"],
                    hyp: ["uint64_t"] * 3, hyp + "_complete": ["uint8_t"]}),
    )
    for version, prototypes in cases:
        names = list(prototypes)
        if version == "6.18.0":
            names += ["free_unref_page", "__rcu_read_unlock_extra", "bpf_rcu_read_lock_debug",
                      hyp + "_extra", "__free_pages_ok_extra"]
        # Leave a nonzero value in W0 even for a source-level void helper.
        bodies = [(0x700 + i * 32, name, (BTI, 0x528000E0, RET))
                  for i, name in enumerate(names)]
        for opts, base in kernel_body_pairs(
                folder, "publish", bodies, version=version,
                symbol_prefixes=("T__rcu_read_", "Tbpf_rcu_", "T__free_pages",
                                 "Tfree_unref_", "T__kvm_nvhe_kvm_iommu_host_stage2_")):
            for pc, name, _ in bodies:
                for text in kernel_sources(neverd, opts, base + pc, folder / "publish.c"):
                    assert "__builtin_trap" not in text, text
                    if name not in prototypes:
                        assert "return 7;" in text, text
                        continue
                    decl = re.search(rf"^(\w+) {name}\(([^)]*)\) \{{", text, re.M)
                    assert decl, text
                    args = [] if decl[2] in ("", "void") else decl[2].split(", ")
                    assert [p.rsplit(" ", 1)[0] for p in args] == prototypes[name], text
                    if name == hyp and version == "6.18.0":
                        assert decl[1] == "int32_t" and "return 7;" in text, text
                    else:
                        assert decl[1] == "void" and "return " not in text, text

    # Request only the caller. Its old X0 is neither a lock argument nor
    # its return. The explicit write to W0 after the call is observable.
    helper, caller = 0x700, 0x800
    bodies = [(helper, "__rcu_read_unlock", (BTI, 0x528000E0, RET)),
              (caller, "reader", (BTI, PUSH_LR, 0x52800220,
                                  branch(caller + 12, helper) | 1 << 31,
                                  0x528000E0, POP_LR, RET))]
    for opts, base in kernel_body_pairs(folder, "reader", bodies, version="6.18.0"):
        for text in kernel_sources(neverd, opts, base + caller, folder / "reader.c"):
            assert re.search(r"(?m)^ +__rcu_read_unlock\(\);", text), text
            assert "return 7;" in text and "__builtin_trap" not in text, text


def check_kernel_output_buffers(neverd, folder):
    """A final buffer address isn't a result. Keep a real status result."""
    prototypes = {
        "find_virt_zone": ["uint64_t", "uint64_t*"],
        "sun6i_r_intc_shutdown": [],
        "gf128mul_4k_bbe": ["be128*", "gf128mul_4k*"],
        "gf128mul_4k_lle": ["be128*", "gf128mul_4k*"],
        "polyval_mul_non4k": ["uint8_t*", "uint8_t*"],
        "ghash_do_update": ["int32_t", "uint64_t*", "char*", "ghash_key*", "char*"],
    }
    names = [*prototypes, "find_virt_zones_extra", "gf128mul_4k_lle_extra"]
    bodies = [(0x700 + i * 32, name, (BTI, 0xD28000E0, RET))
              for i, name in enumerate(names)]
    for opts, base in kernel_body_pairs(
            folder, "buffers", bodies, version="6.6.0",
            symbol_prefixes=("Tfind_virt_", "Tgf128mul_", "Tsun6i_", "Tpolyval_", "Tghash_")):
        for pc, name, _ in bodies:
            for text in kernel_sources(neverd, opts, base + pc, folder / "buffer.c"):
                assert "__builtin_trap" not in text, text
                if name not in prototypes:
                    assert "return 7;" in text, text
                    continue
                decl = re.search(rf"^void {name}\(([^)]*)\) \{{", text, re.M)
                assert decl and "return " not in text, text
                params = [] if decl[1] in ("", "void") else decl[1].split(", ")
                assert [p.rsplit(" ", 1)[0] for p in params] == prototypes[name], text

    helper = "fscrypt_get_test_dummy_key_identifier"
    for version, status in (("5.15.0", True), ("6.12.0", True), ("6.18.0", False)):
        pc = 0x740
        body = (BTI, 0x528000E0, RET) if status else (
            BTI, 0xD10083FF, 0x910003E0, 0x910083FF, RET)
        for opts, base in kernel_body_pairs(folder, "id-buffer", [(pc, helper, body)],
                                            version=version, symbol_prefixes=("Tfscrypt_",)):
            for text in kernel_sources(neverd, opts, base + pc, folder / "buffer.c"):
                assert "__builtin_trap" not in text, text
                decl = re.search(rf"^(\w+) {helper}\(uint8_t\* \w+\) \{{", text, re.M)
                assert decl, text
                if status:
                    assert decl[1] in ("int32_t", "uint32_t") and "return 7;" in text, text
                else:
                    assert decl[1] == "void" and "return " not in text, text


def check_preserved_frame_argument(neverd, folder):
    """Distinguish a dead local address at RET from a consumed or new result."""
    callee, first, thunk, reader = 0x680, 0x800, 0x980, 0x9A0
    copy = (BTI, 0xD2400028, 0xB9000008, RET)  # EOR X8,X1,#1; STR W8,[X0]
    bodies = [(callee, "fill_slot", copy)]
    for i, (name, setup, result) in enumerate((
            ("fill_local", 0x910063E0, NOP),         # ADD X0,SP,#24
            ("read_local", 0x910063E0, 0x2A0803E0),  # MOV W0,W8 after BL
            ("pass_outer", 0x910083E0, NOP),         # caller's frame
    )):
        pc = first + i * 64
        # Save the destination in X19, pass a slot to a helper which leaves
        # X0 intact, then copy the contents of the slot to the destination.
        words = (BTI, 0xA9BE7BFD, 0x910003FD, 0xF9000BF3, 0xAA0003F3, setup,
                 branch(pc + 24, callee) | 1 << 31,
                 0xB9401BE8 if i < 2 else 0xB94023E8, 0xB9000268, result,
                 0xF9400BF3, 0xA8C27BFD, RET)
        bodies.append((pc, name, words))
    bodies.extend(((thunk, "pass_call", (BTI, branch(thunk + 4, first))),
                   (reader, "readback", (BTI, PUSH_LR, branch(reader + 8, thunk) | 1 << 31,
                                         0x91000400, POP_LR, RET))))  # ADD X0,X0,#1
    for i, (name, compare, escape) in enumerate((
            ("loop_head", 0xEB08001F, 0x54000080),  # CMP X0,X8; B.EQ done
            ("narrow", 0x6B08001F, 0x54000080),     # CMP W0,W8
            ("not_equal", 0xEB08001F, 0x54000081),  # B.NE done
    )):
        # X8 is the local list head. Only the full-width equality edge
        # proves that X0 is the head. The backedge uses the actual cursor.
        words = (BTI, 0xD10083FF, 0x910003E8, 0xF9000100, 0xF9400100,
                 compare, escape, 0xF9400000, 0xEB08001F, 0x54FFFFC1,
                 0xF9000022, 0x910083FF, RET)
        bodies.append((0xA00 + i * 64, name, words))
    for i, (name, other) in enumerate((("two_slots", 0x910083E0), ("outer_slot", 0x9100C3E0))):
        # Different preserved arguments reach the join. SP+48 by contrast
        # belongs to the caller even if the other arm passes a local slot.
        pc = 0xB00 + i * 80
        words = (BTI, 0xA9BD7BFD, 0x910003FD, 0xF9000BF3, 0xAA0003F3, 0xB4000082,
                 0x910063E0, branch(pc + 28, callee) | 1 << 31, 0x14000003,
                 other, branch(pc + 40, callee) | 1 << 31, 0xAA0003E8, 0xB9400109,
                 0xB9000269, 0xF9400BF3, 0xA8C37BFD, RET)
        bodies.append((pc, name, words))
    for opts, base in kernel_body_pairs(folder, "slot", bodies):
        output = folder / "slot.c"
        for pc, name, _ in bodies[1:]:
            if pc in (thunk, reader):
                continue
            scratch = name in ("fill_local", "loop_head", "two_slots")
            for text in kernel_sources(neverd, opts, base + pc, output):
                assert ("return;" in text) == scratch, text
                assert ("return " in text) != scratch, text
                assert "__builtin_trap" not in text, text
        # A tail thunk alone is not a use. Include the reader and the same
        # register must survive both the helper and the tail call.
        for pc in (thunk, reader):
            subprocess.run([neverd, "decompile", *opts, f"--func={base + pc:#x}",
                            "--callees", "-o", str(output)], check=True)
            text = output.read_text()
            for at in (first, thunk):
                definition = text.split(f"/* neverd.entry: 0x{base + at:X} */")
                assert len(definition) == 2, text
                body = definition[1].split("\n}", 1)[0]
                assert ("return " in body) == (pc == reader), text
                assert "__builtin_trap" not in body, text


def check_void_scratch_results(neverd, folder):
    # These helpers use X0 at the end of a computation, not as a C result.
    start, delay, dump, end = 0x400, 0x140, 0x150, 0x160
    labels = [("__delay", 0x12, 1, delay, 16),
              ("pcpu_dump_alloc_info", 0x02, 1, dump, 16),
              ("after_dump", 0x12, 1, end, 4)]
    data = make_image(start, extra_symbols=[
        (at, ("t" if typ == 2 else "T") + name) for name, typ, _, at, _ in labels])
    struct.pack_into("<9I", data, delay,
                     BTI, 0x91001000, 0xD5031000, RET,  # wfet x0
                     BTI, 0x39400000, 0x39000020, RET, RET)  # ldrb w0; strb w0
    for elf, base in ((False, 0x531000), (True, 0x680000)):
        path = folder / ("void.elf" if elf else "void.Image")
        path.write_bytes(linked_elf(data, start, base, extra_symbols=labels) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        for text in kernel_sources(neverd, opts, base + delay, folder / "delay.c"):
            assert re.search(r"\bvoid __delay\(uint64_t [^,()]+\)", text), text
            assert "msr s0_3_c1_c0_0" in text and "__builtin_trap" not in text, text
        for text in kernel_sources(neverd, opts, base + dump, folder / "dump.c"):
            assert re.search(r"\bvoid pcpu_dump_alloc_info\([^,()]*\*[^,()]*,"
                             r"[^,()]*pcpu_alloc_info[^,()]*\*[^,()]*\)", text), text
            assert "__builtin_trap" not in text, text


def check_trace_barriers(neverd, folder):
    """Trace synchronization is neither an empty hint nor a write to X0."""
    path = folder / "trace-barriers.bin"
    # Keep X0 live across each barrier and observe it through TRCIT and RET.
    path.write_bytes(struct.pack("<8I", 0xD503223F, 0xD503225F, 0xD50330FF,
                                 0xD509729F, 0xD50972BF, 0xD50B72E0,
                                 0x91001000, RET))  # add x0, x0, #4
    opts = [str(path), "--loader=binary", "--processor=aarch64"]
    expected = ["psb csync", "tsb csync", "sb", "brb iall", "brb inj", "trcit %0"]
    for text in kernel_sources(neverd, opts, 0, folder / "trace-barriers.c"):
        statements = re.findall(r'__asm__ volatile\("([^"]+)"([^;]+);', text)
        assert [asm for asm, _ in statements] == expected, text
        assert all('"memory"' in operands for _, operands in statements), text
        assert '"r"(' in statements[-1][1] and '= __asm__' not in text, text
        assert re.search(r'\bstart\([^)]*\b\w+\s+\w+\)', text), text
        assert 'return ' in text and '__builtin_trap' not in text, text


def check_patch_targets(neverd):
    with tempfile.TemporaryDirectory() as directory:
        check_trace_barriers(neverd, Path(directory))
        check_pstate_register_writes(neverd, Path(directory))
        check_maintenance_patches(neverd, Path(directory))
        check_priority_mask_patches(neverd, Path(directory))
        check_load_alternatives(neverd, Path(directory))
        check_register_alternatives(neverd, Path(directory))
        check_timed_waits(neverd, Path(directory))
        check_void_scratch_results(neverd, Path(directory))
        check_private_termination(neverd, Path(directory))
        for elf in (False, True):
            check_hyp_va_callback(neverd, Path(directory), elf=elf)
            check_physvirt_callback(neverd, Path(directory), elf=elf)
            check_nop_callback(neverd, Path(directory), elf=elf)
            check_kernel_termination(neverd, Path(directory), elf=elf)


def check_alternatives(neverd):
    with tempfile.TemporaryDirectory() as directory:
        check_kernel_sve_context(neverd, Path(directory))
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
        check_file_ioctl(neverd, Path(directory))
        check_instrumented_calls(neverd, Path(directory))
    with tempfile.TemporaryDirectory() as directory:
        check_legacy_calls(neverd, Path(directory))
        check_guest_exit(neverd, Path(directory))
        check_cold_fragment(neverd, Path(directory), 0x220, 0x530000)
        check_cold_entry_evidence(neverd, Path(directory))
        check_split_frames(neverd, Path(directory))
        check_split_calls(neverd, Path(directory))
        check_word_argument_joins(neverd, Path(directory))
        check_bit_reverse_setup(neverd, Path(directory))
        check_stripped_host_calls(neverd, Path(directory))
        check_stripped_nvhe(neverd, Path(directory), 0x140)
        check_register_state(neverd, Path(directory), 0x140, 0)
        check_register_state(neverd, Path(directory), 0x220, 0x530000, elf=True)
        check_kernel_calls(neverd, Path(directory), 0x140, 0)
        check_kernel_calls(neverd, Path(directory), 0x220, 0x530000, elf=True)


def check_idle(neverd):
    with tempfile.TemporaryDirectory() as directory:
        check_idle_calls(neverd, Path(directory), 0x140, 0)
        check_idle_calls(neverd, Path(directory), 0x220, 0x530000, elf=True)
        check_exclusive_cursor(neverd, Path(directory), 0x140, 0)
        check_entry_word_join(neverd, Path(directory), 0x140, 0)
        check_entry_word_join(neverd, Path(directory), 0x220, 0x530000, elf=True)
        check_kernel_init_calls(neverd, Path(directory))
        check_clock_event_calls(neverd, Path(directory))
        check_void_kernel_calls(neverd, Path(directory))
        check_register_dispatch(neverd, Path(directory))
        check_efi_runtime_work(neverd, Path(directory))
        check_efi_runtime_varargs(neverd, Path(directory))
        check_pci_fixup_result(neverd, Path(directory))
        check_pci_fixup_hook(neverd, Path(directory))
        check_process_tick_calls(neverd, Path(directory))
        check_idle_and_reset_hooks(neverd, Path(directory))
        check_irq_esr_hooks(neverd, Path(directory))
        check_pci_fixup_bounds(neverd, Path(directory))
        check_sparse_init_calls(neverd, Path(directory))
        check_internal_kernel_arity(neverd, Path(directory))
        check_log_cleanup_arguments(neverd, Path(directory))
        check_cfi_linker_extent(neverd, Path(directory))
        check_overlapping_pair_stores(neverd, Path(directory))
        check_conditional_counter_write(neverd, Path(directory))
        check_widened_store(neverd, Path(directory))
        check_split_void_exits(neverd, Path(directory))
        check_optional_callback_results(neverd, Path(directory))
        check_warning_results(neverd, Path(directory))
        check_kernel_optional_inputs(neverd, Path(directory))
        check_tick_hook_inputs(neverd, Path(directory))
        check_move_wide_inputs(neverd, Path(directory))
        check_cfi_breaks(neverd, Path(directory))
        check_cfi_restored_argument(neverd, Path(directory))
        check_pmu_callbacks(neverd, Path(directory))
        check_conditional_word_write(neverd, Path(directory))
        check_idle_poll_return_join(neverd, Path(directory), 0x140, 0)
        check_idle_poll_return_join(neverd, Path(directory), 0x220, 0x530000, elf=True)
        check_idle_poll_shared_graph(neverd, Path(directory), 0x140, 0)
        check_idle_poll_shared_graph(neverd, Path(directory), 0x220, 0x580000, elf=True)
        check_idle_poll_loop(neverd, Path(directory), 0x140, 0)
        check_idle_poll_loop(neverd, Path(directory), 0x220, 0x580000, elf=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", required=True)
    parser.add_argument("--group", choices=("Alternatives", "PatchTargets", "Calls",
                                             "CallState", "Idle", "Kallsyms", "KernelABIs"))
    args = parser.parse_args()
    if args.group in (None, "PatchTargets"):
        check_patch_targets(args.neverd)
    if args.group in (None, "Alternatives"):
        check_alternatives(args.neverd)
    if args.group in (None, "Calls"):
        check_calls(args.neverd)
    if args.group in (None, "CallState"):
        with tempfile.TemporaryDirectory() as directory:
            check_preserved_frame_argument(args.neverd, Path(directory))
            check_frame_bounded_preservation(args.neverd, Path(directory))
            check_narrow_result_spill(args.neverd, Path(directory))
            check_atomic_forwarding(args.neverd, Path(directory))
            check_page_table_install(args.neverd, Path(directory))
            check_kvm_call_context(args.neverd, Path(directory))
            check_kvm_handler_inputs(args.neverd, Path(directory))
            check_sve_probe_arguments(args.neverd, Path(directory))
            check_kvm_timer_and_trace(args.neverd, Path(directory))
            check_kvm_guest_queries(args.neverd, Path(directory))
            check_linux_conduits(args.neverd, Path(directory))
            check_psci_reset_calls(args.neverd, Path(directory))
            check_private_kernel_arguments(args.neverd, Path(directory))
            check_kvm_service_types(args.neverd, Path(directory))
            check_kvm_method_types(args.neverd, Path(directory))
            check_kvm_host_types(args.neverd, Path(directory))
            check_kvm_range_calls(args.neverd, Path(directory))
            check_frame_consumers(args.neverd, Path(directory))
            check_gtf_stack_words(args.neverd, Path(directory))
            check_tproxy_words(args.neverd, Path(directory))
            check_listener_words(args.neverd, Path(directory))
            check_unused_pointer_result_slot(args.neverd, Path(directory))
            check_signed_stack_arguments(args.neverd, Path(directory))
            check_loop_call_entry(args.neverd, Path(directory))
            check_kernel_word_views(args.neverd, Path(directory))
            check_split_word_forwarding(args.neverd, Path(directory))
            check_local_hook_names(args.neverd, Path(directory))
            check_kernel_status_calls(args.neverd, Path(directory))
            check_hyp_exec_mapping(args.neverd, Path(directory))
            check_key_link_slots(args.neverd, Path(directory))
            check_wakeup_irq_slots(args.neverd, Path(directory))
            check_relocated_type_comparison(args.neverd, Path(directory))
            check_relocated_acquire_load(args.neverd, Path(directory))
            check_relocated_selected_load(args.neverd, Path(directory))
            check_alternative_pointer_input(args.neverd, Path(directory))
            check_lock_class_slots(args.neverd, Path(directory))
            check_mgmt_stack_slots(args.neverd, Path(directory))
            check_kernel_absolute_zero(args.neverd, Path(directory))
            check_discarded_reads(args.neverd, Path(directory))
            check_counter_dependency(args.neverd, Path(directory))
            check_kernel_publications(args.neverd, Path(directory))
            check_kernel_output_buffers(args.neverd, Path(directory))
            check_user_string_calls(args.neverd, Path(directory))
            check_cfi_void_callbacks(args.neverd, Path(directory))
    if args.group in (None, "Idle"):
        check_idle(args.neverd)
    if args.group in (None, "Kallsyms"):
        with tempfile.TemporaryDirectory() as directory:
            check_split_host_hvc(args.neverd, Path(directory))
            check_guarded_entries(args.neverd, Path(directory))
            check_nvhe_type_words(args.neverd, Path(directory))
            check_pi_local_entries(args.neverd, Path(directory))
            check_framed_type_suffix(args.neverd, Path(directory))
            check_framed_traps(args.neverd, Path(directory))
            check_typed_leaf_chain(args.neverd, Path(directory))
            check_jump_return_markers(args.neverd, Path(directory))
            check_static_key_join(args.neverd, Path(directory))
            check_signed_entry_names(args.neverd, Path(directory))
            check_local_markers(args.neverd, Path(directory))
            check_replacement_entries(args.neverd, Path(directory))
            check_btf_markers(args.neverd, Path(directory))
            check_replacement_end(args.neverd, Path(directory))
            check_signature_replacement_bound(args.neverd, Path(directory))
            check_closed_return_entries(args.neverd, Path(directory))
            check_nvhe_branch_entries(args.neverd, Path(directory))
            check_raw_kernel_platform(args.neverd, Path(directory))
            check_cfi_slots(args.neverd, Path(directory))
            check_cfi_callback(args.neverd, Path(directory))
            check_cfi_format_forwarders(args.neverd, Path(directory))
            check_cfi_format_callers(args.neverd, Path(directory))
            check_cfi_destinations(args.neverd, Path(directory))
            check_cfi_inline_storage(args.neverd, Path(directory))
            check_cfi_external_storage(args.neverd, Path(directory))
            check_alternative_tail_storage(args.neverd, Path(directory))
            check_named_inline_storage(args.neverd, Path(directory))
            check_cfi_landing(args.neverd, Path(directory))
            check_saved_boot_link(args.neverd, Path(directory))
            check_boot_relocation_context(args.neverd, Path(directory))
            check_patchable_entries(args.neverd, Path(directory))
            check_kernel_signature_entries(args.neverd, Path(directory))
            check_kernel_frame_extents(args.neverd, Path(directory))
            check_linker_frames(args.neverd, Path(directory))
            check_embedded_functions(args.neverd, Path(directory))
            check_embedded_parameters(args.neverd, Path(directory))
            check_btf_word_result(args.neverd, Path(directory))
            check_kcfi_definitions(args.neverd, Path(directory))
            check_receiver_call(args.neverd, Path(directory))
            check_receiver_flags(args.neverd, Path(directory))
            check_embedded_scalar_calls(args.neverd, Path(directory))
            check_kernel_entry_prototypes(args.neverd, Path(directory))
            check_initcall_links(args.neverd, Path(directory))
            check_cfi_scalar_groups(args.neverd, Path(directory))
            check_shared_kernel_names(args.neverd, Path(directory))
            check_logged_access(args.neverd, Path(directory))
            check_preserved_destination(args.neverd, Path(directory))
            check_embedded_extents(args.neverd, Path(directory))
            check_syscall_wrapper_tables(args.neverd, Path(directory))
            check_cfi_frame_group(args.neverd, Path(directory))
            check_kallsyms_layouts(args.neverd, Path(directory))
            check_legacy_bss(args.neverd, Path(directory))
            check_register_bank_leaf(args.neverd, Path(directory))
            check_private_simd_call(args.neverd, Path(directory))
            check_private_simd_pair(args.neverd, Path(directory))
            check_private_simd_dispatch(args.neverd, Path(directory))
            check_elf_read_only_formats(args.neverd, Path(directory))
            check_integer_log_widths(args.neverd, Path(directory))
            check_void_log_results(args.neverd, Path(directory))
            check_flat_sections(args.neverd, Path(directory))
            check_efi_sections(args.neverd, Path(directory))
            check_startup_bss(args.neverd, Path(directory))
            check_early_boot_tables(args.neverd, Path(directory))
            check_legacy_bug(args.neverd, Path(directory))
    if args.group in (None, "KernelABIs"):
        with tempfile.TemporaryDirectory() as directory:
            check_rcu_quiescent_state(args.neverd, Path(directory))
            check_rcu_cleanup(args.neverd, Path(directory))
            check_rcu_chain(args.neverd, Path(directory))
            check_rcu_kthread(args.neverd, Path(directory))
            check_idle_clock(args.neverd, Path(directory))
            check_context_transitions(args.neverd, Path(directory))
            check_printk_context(args.neverd, Path(directory))
            check_ftrace_dump(args.neverd, Path(directory))
            check_void_forwarders(args.neverd, Path(directory))
            check_btf_log_receiver(args.neverd, Path(directory))
            check_mmio_trace_calls(args.neverd, Path(directory))
            check_btf_call_joins(args.neverd, Path(directory))
            check_btf_record_cleanup(args.neverd, Path(directory))
            check_btf_checked_record(args.neverd, Path(directory))
            check_legacy_list_release(args.neverd, Path(directory))
            check_dma_rebalance(args.neverd, Path(directory))
            check_hoisted_kernel_pointer(args.neverd, Path(directory))
            check_btf_x0_forwarders(args.neverd, Path(directory))
            check_btf_guarded_returns(args.neverd, Path(directory))
            check_guarded_scalar_observer(args.neverd, Path(directory))
            check_btf_record_results(args.neverd, Path(directory))
            check_btf_volatile_reads(args.neverd, Path(directory))
            check_packed_log_strings(args.neverd, Path(directory))
            check_repeated_table_start(args.neverd, Path(directory))
            check_padded_forwarders(args.neverd, Path(directory))
            check_joined_stack_words(args.neverd, Path(directory))
            check_joined_log_formats(args.neverd, Path(directory))
            check_selected_log_formats(args.neverd, Path(directory))
            check_boot_call_arity(args.neverd, Path(directory))
            check_hyp_init_calls(args.neverd, Path(directory))
            check_hyp_va_width(args.neverd, Path(directory))
            check_allocation_forwarders(args.neverd, Path(directory))
            check_exact_page_calls(args.neverd, Path(directory))
            check_sparse_register_arguments(args.neverd, Path(directory))
            check_text_only_contracts(args.neverd, Path(directory))
            check_boot_page(args.neverd, Path(directory))
            for elf in (False, True):
                check_boot_transfer(args.neverd, Path(directory), elf=elf)
                check_mops(args.neverd, Path(directory), elf=elf)


if __name__ == "__main__":
    main()
