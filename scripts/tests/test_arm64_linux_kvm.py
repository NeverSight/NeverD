#!/usr/bin/env python3
"""Check arm64 Linux hardware vector arrays and shared host continuations."""

import argparse
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from test_arm64_linux_alternatives import (
    AUTIASP, BTI, CONTEXT_TABLE_OFFSET, ISB, NOP, PACIASP, POP_LR, PUSH_LR,
    POP_SCS, PUSH_SCS, REPLACEMENT_OFFSET, RET, add_w0, branch, guest_frame_words,
    kernel_sources, linked_elf, make_image, put_fpsimd_pair,
)


def check_exception_bounds(neverd, folder):
    for bug in (False, True):
        check_table_bounds(neverd, folder, bug)


def check_table_bounds(neverd, folder, bug):
    # The KVM table is unaligned to a page and can be embedded in .text.
    # A reference to the exclusive end must not read the next routine.
    start, fn, table, site = 0x2000, 0x400, 0x748, 0x800
    name, kind = ("__bug_table", "D") if bug else ("__kvm_ex_table", "T")
    begin, end = "__start_" + name, "__stop_" + name
    labels = [(fn, "Tbounds"), (table, kind + begin), (table + 8, kind + end)]
    syms = [("bounds", 0x12, 1, fn, 24), (begin, 0x10, 1, table, 0),
            (end, 0x10, 1, table + 8, 0)]
    for elf in (False, True):
        base = 0xFFFFFFC004000000 if elf else 0xA00000
        data = make_image(start, extra_symbols=labels)
        struct.pack_into("<6I", data, fn, 0x90000008, 0x91000108 | (table << 10),
                         0x90000009, 0x91000129 | ((table + 8) << 10), 0xA9002408, RET)
        struct.pack_into("<ii", data, table, site - table, 1 if bug else site - table)
        struct.pack_into("<II", data, site, 0xD4210000 if bug else ISB, RET)
        path = folder / ("bounds.elf" if elf else "bounds.Image")
        path.write_bytes(linked_elf(data, start, base, extra_symbols=syms) if elf else data)
        opts = ([str(path)] if elf else [str(path), "--loader=binary",
                                         "--processor=aarch64", f"--load-base={base:#x}"])
        for i, text in enumerate(kernel_sources(neverd, opts, base + fn, folder / "bounds.c")):
            body = text.rsplit("{", 1)[1]
            assert "__builtin_trap" not in text and "0xA00748" not in body, text
            if i == 0:
                assert begin in body and end in body, text
            else:
                assert "unk_" in body or (begin in body and end in body), text


def check_hyp_vector_tables(neverd, folder):
    """A vector symbol describes every hardware slot, not just slot zero."""
    start, host, kvm, base = 0x4800, 0x800, 0x1800, 0x750000
    hardened, handler = kvm + 2048, 0x400
    for case in ("bad-last", "bad-gap", "bad-host", "bad-host-edge", "bad-early-ret",
                 "bad-patch", "bad-tail-patch", "bad-tail-callback",
                 "plain", "bti", "elf"):
        path = folder / ("arrays.elf" if case == "elf" else "arrays.Image")
        prefix = "__kvm_nvhe_" if case in ("bti", "elf") else ""
        preamble = [NOP, 0xA9BF07E0]  # NOP; STP X0, X1, [SP, #-16]!
        if prefix:
            preamble.append(0xD503249F)  # BTI J
        size = 15 * 128 + (len(preamble) + 1) * 4
        symbols = [
            ("__kvm_nvhe___kvm_hyp_host_vector", 0x10, 1, host, 1940),
            (prefix + "__kvm_hyp_vector", 0x12, 1, kvm, size),
            (prefix + "__bp_harden_hyp_vecs", 0x10, 1, hardened, 6144),
            ("after_vectors", 0x12, 1, hardened + 6144 + 64, 4)]
        data = make_image(start, contexts=True, extra_symbols=[
            (at, "T" + name) for name, _, _, at, _ in symbols])

        def put(at, words):
            struct.pack_into(f"<{len(words)}I", data, at, *words)

        put(handler, [RET])
        put(host, [NOP] * 512)
        put(kvm, [NOP] * 2048)
        for slot in range(16):
            offset = slot * 128
            source = host + offset
            if slot < 8:
                # EL2 stack check, overflow transfer, real BUG trap, padding.
                words = [0x8B2063FF, 0xCB2063E0, 0x36680080, 0xCB2063E0, 0xCB2063FF,
                         branch(source + 20, handler), branch(source + 24, handler), 0xD4210000]
            elif slot in (8, 12):
                delta = (handler - source - 16) // 4
                words = [0xA9BF07E0, 0xD53C5200, 0xD35A7C00, 0xF100581F,
                         0x54000000 | ((delta & 0x7FFFF) << 5), branch(source + 20, handler)]
            else:
                words = [0xAA1F03E0, 0xD53C4001, 0xD53C4022, 0xD5387403,
                         branch(source + 16, handler)]
            put(source, words)
            dest = kvm + offset
            put(dest, preamble + [branch(dest + len(preamble) * 4, handler)])
            for page in range(3):
                at = hardened + page * 2048 + offset
                body = [0xD503221F]  # ESB
                if page == 1:
                    body += [0xA9BF07E0]
                else:
                    body += [0xD10083FF, 0xA9000FE2, 0xA90107E0, 0x320183E0,
                             0xD4000003, 0xA9400FE2, 0x910043FF]
                if page:
                    body += [NOP] * 4  # room for kvm_patch_vector_branch
                if slot == 15:
                    put(at, [0] * 32)  # .org, not a series of UDF instructions
                tail = dest + 8
                if case == "bad-last" and page == 2 and slot == 15:
                    tail -= 128
                put(at, body + [branch(at + len(body) * 4, tail)])
        if case == "bad-gap":
            put(hardened + 2 * 2048 - 4, [RET])
        if case == "bad-host":
            put(host + 15 * 128 + 16, [RET])
        if case == "bad-host-edge":
            put(host + 8 * 128 + 16, [0x54280000])  # B.EQ beyond executable bytes
        if case == "bad-early-ret":
            for slot in range(16):
                put(hardened + slot * 128 + 4, [RET])
        # Put a real patch in the final slot, well beyond the first tail.
        table = start + CONTEXT_TABLE_OFFSET
        patch = 6140 if case == "bad-patch" else 6016 + 16
        struct.pack_into("<iiHBB", data, table, hardened + patch - table,
                         handler - (table + 4), 0x8001, 4, 0)
        if case == "bad-tail-patch":
            replacement = start + REPLACEMENT_OFFSET + 80
            put(replacement, [NOP])
            struct.pack_into("<iiHBB", data, table, kvm + size - 4 - table,
                             replacement - (table + 4), 17, 4, 4)
        if case == "bad-tail-callback":
            # An unmodelled callback is not a NOP and cannot make a
            # mutable dispatch branch trustworthy.
            struct.pack_into("<iiHBB", data, table, kvm + size - 4 - table,
                             handler - (table + 4), 0x8001, 4, 0)
        elf = case == "elf"
        # An explicit secondary symbol does not limit VBAR to the first slot.
        aliases = [("named_slot", 0x12, 1, kvm + 128, 16)] if elf else []
        # An unwind record can describe just one part of an assembly array.
        frames = [(kvm, 128), (host, 16), (hardened, 256)]
        path.write_bytes(linked_elf(data, start, base, contexts=True, frame_ranges=frames,
                                    extra_symbols=symbols + aliases) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        entries = {int(f["addr"], 16) - base: f for f in json.loads(subprocess.check_output(
            [neverd, "funcs", *opts, "--json"]))}
        if case.startswith("bad-"):
            rejected = host if case.startswith("bad-host") else hardened
            if case.startswith("bad-tail-"):
                # The branch target can still seed an unsized candidate.
                # It must not acquire the unproved multi-root array extent.
                assert not entries.get(kvm, {}).get("size"), (case, entries.get(kvm))
            assert rejected not in entries, (case, entries.get(rejected))
            continue
        for name, _, _, at, span in symbols[:-1]:
            assert at in entries and entries[at]["size"] == span, (case, name, entries.get(at))
            inside = {addr for addr in entries if at < addr < at + span}
            assert inside == ({kvm + 128} if elf and at == kvm else set()), (case, name)
            cfg = json.loads(subprocess.check_output(
                [neverd, "cfg", *opts, f"--func={base + at:#x}", "--json"]))
            starts = {int(block["start"], 16) - base for block in cfg["nodes"]}
            assert set(range(at, at + span, 128)) <= starts, (case, name, starts)
            if at != host:
                assert starts == set(range(at, at + span, 128)), (case, name, starts)
            for text in kernel_sources(neverd, opts, base + at, folder / "vectors.c"):
                assert "naked" in text and "aligned(2048)" in text, (case, text[:400])
                assert "__builtin_trap" not in text and "udf" not in text, case
                if at == hardened:
                    assert text.count(".zero ") == 3, case
                    assert f".Lneverd_aarch64_{base + at:x}+6032 - ." in text, case
                    for slot in range(16):
                        target = base + kvm + slot * 128 + 8
                        assert text.count(f"b __neverd_aarch64_code_{target:x}") == 3, case
                elif at == kvm:
                    assert text.count(f"b __neverd_aarch64_code_{base + handler:x}") == 16, case
                else:
                    assert text.count("brk #0x800") == 8 and text.lower().count("spsr_el2") == 6, case


def check_hyp_stub_dispatch(neverd, folder):
    # hyp-stub.S does not put a callable symbol on a hardware slot. The
    # shared 64-bit synchronous handler has two ERETs and a separate VHE
    # continuation. The last .align belongs to neither handler nor table.
    start, table, sync, final, vhe, park = 0x3000, 0x1000, 0x1A00, 0x1C00, 0x820, 0x500
    for case in ("broken-alias", "bad-padding", "bad-park", "bad-sync", "bad-tail",
                 "patched-branch", "raw", "elf", "hibernate"):
        elf = case == "elf"
        base = 0x680000 if elf else 0x510040
        hibernate = case == "hibernate"
        name = "hibernate_el2_vectors" if hibernate else "__hyp_stub_vectors"
        # Equivalent dispatch with shifted destinations, not extracted bytes.
        code = [0xF100001F, 0x54000061, 0xD51CC001, branch(sync + 12, sync + 32),
                0xF1000C1F, 0x54000000 | (final - sync - 20) // 4 << 5,
                0xD61F0080, 0xD69F03E0, 0xAA1F03E0, 0xD69F03E0]
        transition = [0xD5380401, 0xB4000041, 0xD69F03E0, 0xD51C1100,
                      0xD5384000, 0x927CEC00, 0xD2800121, 0xAA010000,
                      0xD5184000, branch(final + 36, vhe + (4 if case == "bad-tail" else 0))]
        if hibernate:
            code = [0xD51CC018, 0xD69F03E0]  # MSR VBAR_EL2, X24; ERET
        if case == "bad-sync":
            code[2] = NOP
        labels = [(name, 0x10, 1, table, 1924),
                  ("el1_sync" if hibernate else "elx_sync", 0, 1, sync, 4 * len(code)),
                  ("enter_vhe", 0, 1, vhe, 4)]
        if not hibernate:
            labels.append(("__finalise_el2", 0, 1, final, 4 * len(transition)))
        extra = [(a, ("T" if info else "t") + n) for n, info, _, a, _ in labels]
        extra += [(a + n, "tafter_" + label) for label, info, _, a, n in labels if not info]
        data = make_image(start, contexts=True, extra_symbols=extra)

        def put(pc, *ops):
            struct.pack_into(f"<{len(ops)}I", data, pc, *ops)

        put(sync, *code)
        put(final, *transition)
        put(vhe, 0xD69F03E0, RET)
        put(park, *([branch(0, 0)] * 8))
        for idx in range(16):
            at = table + idx * 128
            dest = park + 4 * (idx % 4 + (4 if idx >= 8 else 0))
            if idx == 8 or (not hibernate and idx == 4):
                dest = sync
            if case == "broken-alias" and idx == 7:
                dest = park
            put(at, branch(at, dest), *([NOP] * 31))
        if case == "bad-padding":
            put(table + 9 * 128 + 4, RET)
        if case == "bad-park":
            put(park + 28, branch(park + 28, park))
        if case == "patched-branch":
            record = start + CONTEXT_TABLE_OFFSET
            struct.pack_into("<iiHBB", data, record, table + 1920 - record,
                             vhe - record - 4, 0x8001, 4, 0)
        path = folder / ("stub.elf" if elf else "stub.Image")
        opts = [str(path)]
        if elf:
            data = linked_elf(data, start, base, contexts=True, extra_symbols=labels)
        else:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        path.write_bytes(data)
        entries = {int(f["addr"], 16) - base: f["size"] for f in json.loads(
            subprocess.check_output([neverd, "funcs", *opts, "--json"]))}
        if case in ("broken-alias", "bad-padding", "bad-park", "bad-sync", "patched-branch"):
            assert not entries.get(table), (case, entries.get(table))
            continue
        if case == "bad-tail":
            assert not entries.get(final), entries.get(final)
            continue
        assert entries.get(table) == 1924, (case, entries.get(table))
        assert not any(table < a < table + 2048 for a in entries), case
        cfg = json.loads(subprocess.check_output(
            [neverd, "cfg", *opts, f"--func={base + table:#x}", "--json"]))
        starts = {int(node["start"], 16) - base for node in cfg["nodes"]}
        assert set(range(table, table + 2048, 128)) <= starts, starts
        for text in kernel_sources(neverd, opts, base + table, folder / "stub.c"):
            assert "aligned(2048)" in text and text.count("b __neverd_aarch64_code_") == 16, text
        if hibernate:
            continue
        for at, ops in ((sync, code), (final, transition)):
            assert entries.get(at) == 4 * len(ops), (case, at, entries.get(at))
            for text in kernel_sources(neverd, opts, base + at, folder / "handler.c"):
                assert "naked" in text and "__builtin_trap" not in text, text
                if at == sync:
                    assert "vbar_el2" in text.lower() and "br x4" in text, text
                    assert f"__neverd_aarch64_code_{base + final:x}" in text, text
                else:
                    assert "hcr_el2" in text.lower() and "spsr_el1" in text.lower(), text
                    assert f"b __neverd_aarch64_code_{base + vhe:x}" in text, text


def check_trans_pgd_vectors(neverd, folder):
    # trans_pgd-asm.S places each local label *before* the alignment.
    # Thus slot 1 actually branches to the NOP at table + 4, not slot 0.
    start, table, base = 0x3000, 0x1000, 0x460000
    sync = [0xF100001F, 0x54000081, 0xD51CC001, 0xAA1F03E0, 0xD69F03E0,
            0xF100041F, 0x540000C1, 0xAA0203E0, 0xAA0403E2, 0xAA0103E4,
            0xAA0303E1, 0xD61F0080, 0xD2A175A0, 0xF2994220, 0xD69F03E0]
    for case in ("image", "elf", "label", "gap", "exit", "wrong-loop",
                 "short-elf", "foreign-elf"):
        elf = case.endswith("elf")
        size = 1924 if case == "short-elf" else 2048
        symbols = [("trans_pgd_stub_vectors", 0x10, 1, table, size)]
        words = [NOP] * 512
        at = 0
        for i in range(16):
            pc = 128 * i
            label = ("hyp_stub_" + ("el2t", "el2h", "el1", "32b_el1")[i // 4]
                     + "_" + ("sync", "irq", "fiq", "error")[i % 4] + "_invalid")
            if i == 8:
                label = "el1_sync"
                code = sync
            else:
                code = [branch(pc, at)]
            words[pc // 4:pc // 4 + len(code)] = code
            end = pc + 4 * len(code)
            symbols.append((label, 0, 1, table + at, end - at))
            at = end
        symbols.append(("__trans_pgd_stub_vectors_end", 0, 1, table + 2048, 0))
        if case == "foreign-elf":
            symbols.append(("other_function", 0x12, 1, table + 128, 4))
        flat = [(a, ("T" if info else "t") + name) for name, info, _, a, _ in symbols]
        if case == "label":
            flat.append((table + 128 + 4, "Tother_function"))
        if case == "gap":
            words[1] = RET
        if case == "exit":
            words[8 * 32 + 11] = RET
        if case == "wrong-loop":
            words[9 * 32] = branch(9 * 128, 8 * 128)
        data = make_image(start, contexts=True, extra_symbols=flat)
        struct.pack_into("<512I", data, table, *words)
        path = folder / ("transfer.elf" if elf else "transfer.Image")
        path.write_bytes(linked_elf(data, start, base, contexts=True,
                                    extra_symbols=symbols) if elf else data)
        opts = ([str(path)] if elf else [str(path), "--loader=binary",
                                         "--processor=aarch64", f"--load-base={base:#x}"])
        entries = {int(f["addr"], 16) - base: f["size"] for f in json.loads(
            subprocess.check_output([neverd, "funcs", *opts, "--json"]))}
        if case not in ("image", "elf"):
            assert entries.get(table) != 2048, (case, entries.get(table))
            continue
        assert entries.get(table) == 2048, (case, entries.get(table))
        assert not any(table < a < table + 2048 for a in entries), entries
        for text in kernel_sources(neverd, opts, base + table, folder / "transfer.c"):
            assert "_Noreturn" in text and text.count("eret") == 2, text
            assert "br x4" in text and text.count(".fill ") == 16, text
            assert "__builtin_trap" not in text, text


def check_hyp_vector_stubs(neverd, folder):
    # Only the exact B destination of a matching vector-table slot is an
    # entry. A nearby B . or an unreferenced panic branch proves nothing.
    start, stub, kvm = 0x2800, 0x800, 0x1000
    park, sync, local, fiq, panic = 0x300, 0x320, 0x324, 0x328, 0x400
    output = folder / "vector.c"
    for case in ("wrong-slot", "foreign", "plain", "bti", "hibernate", "elf"):
        elf = case == "elf"
        base = 0x610040 if case == "hibernate" else 0x610000
        table = "hibernate_el2_vectors" if case == "hibernate" else "__hyp_stub_vectors"
        prefix = "__kvm_nvhe_" if case in ("bti", "foreign") else ""
        path = folder / ("vector.elf" if elf else "vector.Image")
        symbols = [
            (table, 0x10, 1, stub, 1924),
            (prefix + "__kvm_hyp_vector", 0x10, 1, kvm, 1936),
            ("el2_sync_invalid", 0, 1, park, 4),
            ("el2_irq_invalid", 0, 1, park + 4, 4),
            (prefix + "el2t_sync_invalid", 0, 1, sync, 4),
            (prefix + "el2t_irq_invalid", 0, 1, local, 4),
            ("el1_fiq_invalid", 0, 1, fiq, 4),
            (("" if case == "foreign" else prefix) + "__guest_exit_panic", 0x10, 1, panic, 0),
            ("after_panic", 0x12, 1, panic + 4, 4)]
        data = make_image(start, contexts=True, extra_symbols=[
            (at, ("T" if info else "t") + name) for name, info, _, at, _ in symbols],
            symbol_prefixes=("tel2t_sync_", "Thibernate_el2_"))
        # Avoid generic discovery through an unrelated zero-padding cue.
        struct.pack_into("<24I", data, park - 64, *([NOP] * 24))
        struct.pack_into("<II", data, park, branch(0, 0), branch(0, 0))
        struct.pack_into("<I", data, stub, branch(stub, park + (4 if case == "wrong-slot" else 0)))
        struct.pack_into("<3I", data, sync, *(branch(at, panic) for at in (sync, local, fiq)))
        struct.pack_into("<II", data, panic, RET, RET)
        for slot, dest in ((0, sync), (10, fiq)):
            at = kvm + (slot + (1 if case == "wrong-slot" else 0)) * 128
            preamble = [NOP, 0xA9BF07E0]
            if case == "bti":
                preamble.append(0xD503249F)  # bti j
            struct.pack_into(f"<{len(preamble) + 1}I", data, at, *preamble,
                             branch(at + 4 * len(preamble), dest))
        path.write_bytes(linked_elf(data, start, base, contexts=True,
                                    extra_symbols=symbols) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        entries = {int(f["addr"], 16) - base: f for f in json.loads(subprocess.check_output(
            [neverd, "funcs", *opts, "--json"]))}
        assert local not in entries and park + 4 not in entries, case
        if case == "wrong-slot":
            assert sync not in entries and park not in entries, case
            continue
        if case == "foreign":
            assert sync not in entries, case
            continue
        for at in ([park, sync] if prefix else [park, sync, fiq]):
            assert at in entries and entries[at]["size"] == 4, (case, hex(at))
            for text in kernel_sources(neverd, opts, base + at, output):
                target = ".+0" if at == park else f"__neverd_aarch64_code_{base + panic:x}"
                assert "__attribute__((naked))" in text and f'"b {target}"' in text, text
                assert "__builtin_trap" not in text, text


def unnamed_host_abort(data, entry, dabt, record, escape):
    # ESR.S1PTW bypasses __kvm_at. No instruction sets up x0 for the
    # host DABT helper: the interrupted context is forwarded unchanged.
    pc = entry + 32
    mapping, reclaim = dabt + 72, dabt + 88
    words = (PACIASP, PUSH_LR, 0xD53C5201, 0xD53C6013, 0x37380141,
             0x2A1F03E8, 0xD53C400A, 0xD53C402B, 0xD5087813, ISB,
             0x14000004, 0xD51C400A, 0xD51C402B, 0x128001A8,
             0xAA1303E2, branch(entry + 60, dabt) | 1 << 31,
             # -ENOMEM is a status check, not an argument to reclaim().
             branch(entry + 64, mapping) | 1 << 31, 0x3100301F, 0x540000A1,
             branch(entry + 76, reclaim) | 1 << 31, 0x35000060,
             branch(entry + 84, mapping) | 1 << 31, branch(88, 92),
             POP_LR, AUTIASP, RET, 0xD4210000, 0xD5385201)
    struct.pack_into(f"<{len(words) + 1}I", data, entry - 4, RET, *words)
    struct.pack_into("<ii", data, record, pc - record, pc + 12 - (record + 4))
    # The callback consumes w1, x0 and x2. Only on success does the
    # helper advance ELR_EL2. A branch out invalidates the signed bound.
    words = (PACIASP, PUSH_LR, 0x2A0103E8, 0xAA0003E1, 0xF940000A,
             0xCB1F0043, 0x2A0803E2, 0xD63F0140, 0x360000C0,
             0xD53C4028, 0x52800020, 0x91001108, 0xD51C4028,
             branch(52, 72 if escape else 60), 0x2A1F03E0,
             POP_LR, AUTIASP, RET, PACIASP, 0x12800160, AUTIASP, RET,
             PACIASP, PUSH_LR, 0x2A1F03E0, branch(100, 116) | 1 << 31,
             POP_LR, AUTIASP, RET, PACIASP, 0x11000400, AUTIASP, RET)
    struct.pack_into(f"<{len(words)}I", data, dabt, *words)


def host_frame_words(prologue, skip, restore, handler, target):
    # Save x0-x1 from the exception stack, and x2-x30 directly. x29
    # keeps the frame pointer across handle_trap, including the x8 slot.
    return [*prologue, 0x90000001, 0x91000020, 0xD53CD041, 0x8B010000, 0x91000000,
             0xA9010C02, 0xA8C10FE2, 0xA9000C02, 0xA9021404, 0xA9031C06, 0xA9042408,
             0xA9052C0A, 0xA906340C, 0xA9073C0E, 0xA9084410, 0xF9004812, 0xA909D013,
             0xA90AD815, 0xA90BE017, 0xA90CE819, 0xA90DF01B, 0xA90EF81D, 0xAA0003FD,
             *skip, branch(restore - 4, handler) | 1 << 31, *skip,
             0xA94007A0, 0xA9410FA2, 0xA94217A4, 0xA9431FA6, 0xA94427A8, 0xA9452FAA,
             0xA94637AC, 0xA9473FAE, 0xA94847B0, 0xF9404BB2, 0xA949D3B3, 0xA94ADBB5,
             0xA94BE3B7, 0xA94CEBB9, 0xA94DF3BB, 0xA94EFBBD, 0xD69F03E0, 0xD503379F,
             ISB, *prologue, 0xAA0003FD, branch(handler - 4, target), RET]


def check_debug_switches(neverd, folder, data, table, known, guest, symbols):
    # Two instruction schedules for the same vCPU debug-state exchange. Only
    # the VHE pair has names, shadow-stack operations and patchable TPIDR.
    (vhe, host, save, restore, caller, mask, other) = (a for a, _ in symbols)
    flags, pointer, context, state = 0x520, 0x528, 0xA0, 0x980
    expect, changes = {}, {}
    run_changes = {}

    def emit(at, words):
        struct.pack_into(f"<{len(words)}I", data, at, *words)

    def patch(site, target, cap, size, replacement):
        nonlocal table
        struct.pack_into("<iiHBB", data, table, site - table, target - (table + 4),
                         cap, size, replacement)
        table += 12

    emit(mask, [BTI, RET, BTI, RET])
    for named, enter, to_guest, to_host, put, get, run in (
            (True, known, vhe, host, save, restore, caller),
            (False, guest, guest + 0x300, guest + 0x3C0, guest + 0x480,
             guest + 0x490, guest + 0x4A0)):
        scs = [PUSH_SCS] if named else []
        pop = [POP_SCS] if named else []
        emit(put, [0xF9000001, RET])  # str x1, [x0]
        emit(get, [0xF9000020, RET])  # str x0, [x1]
        # The same x20 is forwarded to the switch pair and guest entry.
        calls = [PACIASP, *scs, 0xD100C3FF, 0xA9017BFD, 0xA9024FF4, 0x910043FD,
                 0xAA0003F4]  # sub sp; save FP/LR, X20/X19; mov x20, x0
        if not named:
            changes["unsigned-caller"] = [(run, NOP)]
            changes["foreign-vcpu"] = [(run + 20, 0xAA0103F4)]
        for target in (to_guest, enter, to_host):
            calls.append(0xAA1403E0)
            calls.append(branch(run + len(calls) * 4, target) | 1 << 31)
            if target == enter:
                calls.extend([0xF90003E0, NOP])  # str x0, [sp]
        load = run + len(calls) * 4
        emit(run, [*calls, 0xB94003E0, 0xA9424FF4, 0xA9417BFD, 0x9100C3FF,
                   *pop, AUTIASP, RET])  # ldr w0, [sp] then restore
        if not named:
            skip = load - 12
            changes["unreachable-host"] = [(skip, branch(skip, load))]
            run_changes["wrong-slot"] = [(load, 0xB9400BE0)]
            run_changes["wide-result"] = [(load, 0xF94003E0)]
            wrapper = run + 0x80
            emit(wrapper, [PACIASP, PUSH_LR, branch(wrapper + 8, run) | 1 << 31,
                           0x93407C02, POP_LR, AUTIASP, RET])  # sxtw x2, w0
            run_changes["unsigned-use"] = [(wrapper + 12, 0x2A0003E2)]
        for returning, at in enumerate((to_guest, to_host)):
            frame = ([0xA9BD7BFD, 0xF9000BF5, 0xA9024FF4] if returning else
                     [0xA9BE7BFD, 0xA9014FF4])
            words = [PACIASP, *scs, *frame, 0x910003FD, 0x39400008 | flags << 10]
            guard = len(words)
            words.append(0)  # tbz w8, #0, epilogue
            if returning:
                words.append(0xAA0003F3)  # x19 holds the vCPU across both calls
            tp = 0xD538D088 if named else 0xD53CD048
            words.append(0x90000009 if named else 0xB0000009)  # adrp x9
            base = 0x91000129 | (0x680 if named else 0x920) << 10
            words.extend([tp, base] if returning else [base, tp])
            if named:
                replacement = known - 64 + returning * 4
                emit(replacement, [0xD53CD048])
                patch(at + words.index(tp) * 4, replacement, 17, 4, 4)
            reg = 0 if returning else 19
            words.append(0xF9400000 | pointer << 7 | reg)
            if returning:
                words.append(0x91000261 | context << 10)
                # Host state and per-CPU context use opposite register pairs.
                words.extend([0x91000274 | state << 10, 0x8B090115] if named else
                             [0x8B090114, 0x91000275 | state << 10])
            else:
                words.extend([0x91000014 | context << 10, 0x91000000 | state << 10,
                              0x8B090101])
            if not named and returning:
                changes["foreign-callback"] = [(table + 4, (other - (table + 4)) & 0xFFFFFFFF)]
                move = (guard + 1) * 4
                changes["live-x1"] = [(at + move, 0xAA0103F3)]
                changes["both-live-x1"] = [(at + move, 0xAA0103F3),
                                             (host + move + 4, 0xAA0103F3)]
            if not named and not returning:
                changes["unsaved-temp"] = [(at + (len(words) - 3) * 4, 0x9100001B | context << 10)]
                patch_interior = at + len(words) * 4
            patch(at + len(words) * 4, mask, 65, 20, 0)
            # kvm_update_va_mask patches AND; ROR; ADD; ADD (high); ROR.
            same = reg << 5 | reg
            rotate = reg << 16 | same
            words.extend([0x92400000 | same, 0x93C00400 | rotate, 0x91000000 | same,
                          0x91400000 | same, 0x93C0FC00 | rotate])
            if not named:
                bl = at + len(words) * 4
                changes.setdefault("helper-inside-mask", []).append(
                    (bl, branch(bl, patch_interior) | 1 << 31))
                if not returning:
                    changes["unsaved-temp"].append((bl + 8, 0xAA1B03E1))
            words.append(branch(at + len(words) * 4, put) | 1 << 31)
            words.extend([0xAA1403E0, 0xAA1503E1] if returning and named else
                         [0xAA1503E0 if returning else 0xAA1303E0, 0xAA1403E1])
            words.append(branch(at + len(words) * 4, get) | 1 << 31)
            if returning:
                words.extend([0xF9400268 | flags << 7, 0x927FF908, 0xF9000268 | flags << 7])
                if not named:
                    changes["wrong-store"] = [(at + len(words) * 4 - 4, 0xF9000268 | pointer << 7)]
            words[guard] = 0x36000008 | (len(words) - guard) << 5
            words.extend([0xA9424FF4, 0xF9400BF5, 0xA8C37BFD] if returning else
                         [0xA9414FF4, 0xA8C27BFD])
            words.extend([*pop, AUTIASP, RET])
            if named and not returning:
                # A valid pair of names and an unchanged local mask
                # callback cannot corroborate mismatched authentication.
                changes["unmatched-key"] = [(at + (len(words) - 2) * 4, 0xD50323FF)]
            name = symbols[returning][1][1:] if named else None
            expect[at] = (name, len(words) * 4, put, get)
            emit(at, words)

    base = 0x690000
    for case, edits in [("paired", []), *changes.items(), *run_changes.items()]:
        image = bytearray(data)
        for at, word in edits:
            struct.pack_into("<I", image, at, word)
        path = folder / f"debug-{case}.Image"
        path.write_bytes(image)
        opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        entries = {int(r["addr"], 16) - base: r for r in rows}
        if case == "paired" or case in run_changes:
            for text in kernel_sources(neverd, opts, base + run, folder / "run.c"):
                pattern = rf"\bint32_t sub_{base + run:X}\([^,()]*kvm_vcpu[^,()]*\)"
                assert bool(re.search(pattern, text)) == (case == "paired"), (case, text)
                if case == "paired":
                    assert "__builtin_trap" not in text, text
            if case in run_changes:
                # The two exchanges remain valid even without a signed
                # narrow result for their caller.
                assert all(entries[pc]["size"] == row[1] for pc, row in expect.items())
                continue
        for at, (name, size, put, get) in expect.items():
            fn = name or f"sub_{base + at:X}"
            signature = rf"\bvoid {fn}\([^,()]*\*[^,()]*\)\s*\{{"
            if edits:
                # A direct BL can still discover the address; the pair no
                # longer proves its extent or a single-vCPU prototype.
                if at == vhe and case in ("unmatched-key", "unsigned-caller"):
                    assert at not in entries or entries[at]["size"] != size, (case, entries[at])
                if not name:
                    assert at not in entries or entries[at]["size"] != size, (case, entries[at])
                    if at in entries:
                        text = next(kernel_sources(neverd, opts, base + at, folder / "debug.c"))
                        assert not re.search(signature, text), (case, text)
                continue
            assert at in entries and entries[at]["name"] == fn, fn
            assert entries[at]["size"] == size, entries[at]
            for text in kernel_sources(neverd, opts, base + at, folder / "debug.c"):
                assert re.search(signature, text), text
                assert "__builtin_trap" not in text, text
                calls = re.findall(r"bl __neverd_aarch64_code_([0-9a-f]+)", text)
                assert calls == [f"{base + put:x}", f"{base + get:x}"], text
                assert text.count(".pushsection .altinstructions,") == (2 if name else 1), text
                assert f".long __neverd_aarch64_code_{base + mask:x} - ." in text, text
                assert ".hword 65" in text and text.count(".byte 20, 0") == 1, text
                if name:
                    assert ".hword 17" in text and ".byte 4, 4" in text, text
                    assert "mrs x8, tpidr_el2" in text.lower(), text


def check_nvhe_vcpu_calls(neverd, folder):
    # The same handlers occupy different slots. A lookalike name must
    # retain the unknown HVC's full register inputs, not the put contract.
    start, entry, table = 0x1000, 0x380, 0x580
    for elf, version, order in ((False, "5.15.0-android14-1", ("put", "load", "put_other")),
                                (True, "6.12.0", ("load", "put_other", "put"))):
        base = 0x650000 if elf else 0x420000
        link = base if elf else 0xFFFF800012000000
        size = 8 * (len(order) + 1)
        symbols = [(table, "d__kvm_nvhe_host_hcall", size), (table + size, "dafter_table", 8)]
        targets = [0]
        for i, name in enumerate(order):
            addr = entry + 0x80 + i * 4
            targets.append(link + addr)
            symbols.extend(((entry + i * 20, "Tinvoke_" + name, 20),
                            (addr, "t__kvm_nvhe_handle___pkvm_vcpu_" + name, 4)))
        data = make_image(start, version=version, extra_symbols=[
            (addr, typed) for addr, typed, _ in symbols])
        struct.pack_into(f"<{len(targets)}Q", data, table, *targets)
        for slot, target in enumerate(targets[1:], 1):
            struct.pack_into("<5I", data, entry + (slot - 1) * 20, BTI, 0x52800000 | slot << 5,
                             0x72B8C000, 0xD4000002, RET)  # mov/movk w0; hvc #0
            struct.pack_into("<I", data, target - link, RET)
        path = folder / ("vcpu.elf" if elf else "vcpu.Image")
        path.write_bytes(linked_elf(data, start, base, extra_symbols=[
            (name[1:], 0x11 if name[0] == "d" else 0x12, 1, addr, size)
            for addr, name, size in symbols]) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        for i, name in enumerate(order):
            inputs = {"put": 1, "load": 4, "put_other": 8}[name]
            for text in kernel_sources(neverd, opts, base + entry + i * 20, folder / "vcpu.c"):
                assert "hvc #0" in text and "__builtin_trap" not in text, text
                regs = re.findall(r' __asm__\("x(\d+)"\) =', text)
                assert set(map(int, regs)) == set(range(inputs)), (name, text)
                # Even the selector-only call returns X0-X3.
                assert text.count('"+r"') == min(4, inputs), text
                assert text.count('"=r"') == max(0, 4 - inputs), text
                if name == "put":
                    assert re.search(r"\bvoid \w+\((?:void)?\) \{", text), text


def check_nvhe_host(neverd, folder):
    check_nvhe_vcpu_calls(neverd, folder)
    # nVHE's incoming host frame is machine state, not C parameters. A
    # separate __host_enter takes a context pointer and shares the restore.
    base = 0x530000
    path, output = folder / "host.Image", folder / "host.c"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    prefix = "__kvm_nvhe_"
    anonymous = ("wrong-vector", "wrong-barrier", "wrong-copy", "wrong-panic",
                 "wrong-stub", "stored-stub", "patched-stub", "inline-hvc", "split-hvc",
                 "debug-switch", "vector-copy", "vector-mismatch", "vector-patch")
    for case in ("global", "wrong-target", "missing-x18", "patched-restore",
                 "plain", "bti", "pauth", *anonymous):
        stripped = case in anonymous
        start = 0x2A00 if stripped else 0x220
        leave = 0x800 if stripped else start + 0x34
        prologue = [] if case == "plain" else [BTI]
        skip = [branch(0, 8), NOP] if case == "pauth" else []
        restore = leave + 96 + 4 * (len(prologue) + len(skip))
        loads = restore + 4 * len(skip)
        enter = loads + 76
        target = restore + (16 if case == "wrong-target" else 0)
        handler = enter + 8 + 4 * len(prologue)
        labels = [(leave, "T__host_exit"), (restore, "t__host_enter_restore_full"),
                  (loads + 16, ("T" if case == "global" else "t") + "__host_enter_for_panic"),
                  (loads + 64, "t__host_enter_without_restoring"), (enter, "T__host_enter"),
                  (handler, "Thandle_trap")]
        if skip:
            labels.extend(((restore - 4, "t__skip_pauth_save"), (loads, "t__skip_pauth_restore")))
        if stripped:
            # Some Images omit all nVHE labels. The host's synchronous
            # vector saves x0,x1 and branches back to the context save.
            parked, slot, ex = leave - 0x34, leave + 0xC00, 0x2800
            stubs, vectors = 0x1B00, ex - 0x800
            slots = [0, 1, 2, 3, 5, 6]
            if case == "inline-hvc":
                slots.append(10)  # Older KVM has an invalid EL1 FIQ vector too.
            known, guest = 0x400, slot + 32
            extra = []
            # The no-vCPU branch and the stored LR both point here. Keep
            # the shared target anonymous; only its signed, non-returning
            # frame owns the following replacement words.
            states = []
            after = 208
            if case.startswith("vector-"):
                states = [(known + after, "T__fpsimd_save_state"),
                          (known + after + 88, "T__fpsimd_restore_state")]
                if case == "vector-patch":
                    extra.append((guest + after + 4, stubs - 32, 9, 4))
                after += 88 + 100
            hyp = guest + after
            if case in ("inline-hvc", "split-hvc"):
                abort, dabt = hyp + 128, hyp + 256
                extra.extend(((hyp + 12, hyp + 32, 37, 4),
                              (abort + 8, abort + 108, 37, 4)))
            if case == "stored-stub":
                extra.append((stubs - 32, stubs + 4, 37, 4))
            if case == "patched-stub":
                extra.append((stubs + 4, stubs - 32, 37, 4))
            debug = []
            if case == "debug-switch":
                debug = [(0x100, "T__debug_switch_to_guest"), (0x170, "T__debug_switch_to_host"),
                         (0x1F8, "tdebug_save"), (0x200, "tdebug_restore"), (0x210, "Trun_vcpu"),
                         (0x280, "tkvm_update_va_mask"), (0x288, "tother_callback")]
                extra.extend([(0, 0, 0, 0)] * 6)  # check_debug_switches fills the six ALT records.
            data = make_image(start, contexts=True, overlap=True, extra_records=extra,
                              symbol_prefixes=("Thyp_pan",), extra_symbols=[
                *debug,
                (known, "T__guest_enter"), (known + 40, "T__guest_exit_panic"),
                (known + 120, "T__guest_exit"), (known + 160, "tabort_guest_exit_start"),
                (known + 164, "tabort_guest_exit_end"), *states, (known + after, "Thyp_panic"),
                (parked, "tel1_error_invalid"), (ex, "T__start___kvm_ex_table"),
                (ex + (40 if case in ("inline-hvc", "split-hvc") else 32),
                 "T__stop___kvm_ex_table")])
            # Both copies of entry.S have the same exception window. Only
            # relocated operands are allowed to differ in the hidden copy.
            for at, pos in ((known, ex), (guest, ex + 16)):
                frame = guest_frame_words(at + 40, at + after)
                if at == guest:
                    for index in (2, 11, 18):
                        frame[index] |= 8 << 10
                    if case == "wrong-copy":
                        frame[-12] = 0xAA0003E6  # mov x6, x0 instead of x5
                struct.pack_into("<53I", data, at, *frame, 0xD50330FF, NOP, RET)
                if states:
                    put_fpsimd_pair(data, at + 208, at + 208 + 88)
                    if at == guest and case == "vector-mismatch":
                        struct.pack_into("<I", data, at + 208 + 32, NOP)
                    struct.pack_into("<I", data, at + after, RET)
                for delta in (0, 4):
                    struct.pack_into("<ii", data, pos, at + 160 + delta - pos,
                                     at + 172 - (pos + 4))
                    pos += 8
            if case in ("inline-hvc", "split-hvc"):
                unnamed_host_abort(data, abort, dabt, ex + 32, case == "split-hvc")
                caller = hyp + 64
                struct.pack_into("<9I", data, hyp, PACIASP, PUSH_LR, 0xD53C4013, NOP,
                                 0xD53C4034, branch(hyp + 20, caller + 16) | 1 << 31,
                                 RET if case == "split-hvc" else 0xD4210000,
                                 branch(hyp + 28, hyp + 20), 0xD5384013)
                struct.pack_into("<5I", data, caller, BTI, add_w0(17),
                                 branch(caller + 8, hyp) | 1 << 31, RET, 0xD4210000)
            # Each invalid KVM vector pushes x0 and x1, then branches to
            # its own four-byte stub. An adjacent B . has no incoming slot.
            struct.pack_into("<24I", data, stubs - 64, *([NOP] * 24))
            for i, index in enumerate(slots):
                at = vectors + index * 128
                stub = stubs + i * 4
                jump = stub + (4 if case == "wrong-stub" and index == 1 else 0)
                panic = known if case == "wrong-panic" and index == 5 else guest
                struct.pack_into("<3I", data, at, NOP, 0xA9BF07E0, branch(at + 8, jump))
                struct.pack_into("<I", data, stub, branch(stub, panic + 40))
            struct.pack_into("<I", data, stubs + len(slots) * 4, branch(0, 0))
            struct.pack_into("<I", data, parked, branch(parked, parked))
            struct.pack_into("<4I", data, slot, 0xA9BF07E0, 0xD53C5200, 0xD35A7C00, 0xF100581F)
            if case == "split-hvc":
                hvc = handler + 16
                jump = 0x54000000 | (((hvc - slot - 16) // 4) & 0x7FFFF) << 5
                struct.pack_into("<2I", data, slot + 16, jump, branch(slot + 20, leave))
                struct.pack_into("<2I", data, hvc, BTI, 0xA94007E0)
            else:
                trap = enter if case == "wrong-vector" else leave
                jump = 0x54000001 | (((trap - slot - 16) // 4) & 0x7FFFF) << 5
                struct.pack_into("<2I", data, slot + 16, jump, 0xA94007E0)
        else:
            data = make_image(start, contexts=True, extra_symbols=[
                (at, name[0] + prefix + name[1:]) for at, name in labels])
        words = host_frame_words(prologue, skip, restore, handler, target)
        struct.pack_into(f"<{len(words)}I", data, leave, *words)
        # The speculation barrier is patchable (SB; NOP). It cannot turn
        # an ERET into a fall-through to __host_enter.
        table, repl = start + CONTEXT_TABLE_OFFSET, start + REPLACEMENT_OFFSET
        if stripped:
            repl = guest - 8
            for pos, at in ((table + 12, known), (table + 24, guest)):
                struct.pack_into("<iiHBB", data, pos, at + 32 - pos, at + 200 - (pos + 4),
                                 37, 8, 8)
        struct.pack_into("<iiHBB", data, table, enter - 8 - table, repl - (table + 4), 37, 8, 8)
        struct.pack_into("<2I", data, repl, NOP if case == "wrong-barrier" else 0xD50330FF, NOP)
        if case == "missing-x18":
            struct.pack_into("<I", data, loads + 36, NOP)
        if case == "patched-restore":
            struct.pack_into("<iiHBB", data, table, loads + 24 - table,
                             handler - (table + 4), 0x8001, 4, 0)
        if case == "debug-switch":
            check_debug_switches(neverd, folder, data, table + 36, known, guest, debug)
            continue
        path.write_bytes(data)
        listing = subprocess.check_output([neverd, "funcs", *opts, "--json"], text=True)
        entries = {int(row["addr"], 16) - base: row for row in json.loads(listing)}
        if case in ("global", "wrong-target", "missing-x18", "patched-restore"):
            assert leave not in entries or entries[leave]["size"] <= restore - leave, case
            continue
        if stripped:
            assert entries[parked]["size"] == 4, entries[parked]
            if case in ("wrong-vector", "wrong-barrier"):
                assert leave not in entries or entries[leave]["size"] != enter - leave, case
                continue
            assert entries[known]["size"] == 200, entries[known]
            if states:
                for at, size in ((guest + 208, 88), (guest + 208 + 88, 100)):
                    if case != "vector-copy":
                        assert at not in entries or entries[at]["size"] != size, case
                        continue
                    assert entries[at]["size"] == size, entries[at]
                    name = f"sub_{base + at:X}"
                    assert entries[at]["name"] == name, entries[at]
                    for text in kernel_sources(neverd, opts, base + at, output):
                        assert f"void {name}(" in text and "naked" in text, text
                        assert "__builtin_trap" not in text, text
                continue
            if case in ("wrong-copy", "wrong-panic", "wrong-stub", "stored-stub", "patched-stub"):
                assert all(stubs + 4 * i not in entries for i in range(len(slots))), case
            else:
                for i in range(len(slots)):
                    at = stubs + 4 * i
                    assert at in entries and entries[at]["size"] == 4, (case, hex(at))
                    assert entries[at]["name"] == f"sub_{base + at:X}", entries[at]
                assert stubs + len(slots) * 4 not in entries, case
                for text in kernel_sources(neverd, opts, base + stubs, output):
                    assert "__attribute__((naked))" in text and "__builtin_trap" not in text, text
                    assert f'"b __neverd_aarch64_code_{base + guest + 40:x}"' in text, text
            if case == "wrong-copy":
                assert guest not in entries or entries[guest]["size"] != 200, case
                continue
            if case == "split-hvc":
                assert entries[hyp]["size"] != 32, entries[hyp]
                assert entries[dabt]["size"] != 72, entries[dabt]
            if case == "inline-hvc":
                assert entries[abort]["size"] == 108, entries[abort]
                assert entries[dabt]["size"] == 72, entries[dabt]
                for text in kernel_sources(neverd, opts, base + abort, output):
                    assert re.search(rf"sub_{base + dabt:X}\([^,;]*host_ctxt\b[^,;]*,", text), text
                    assert re.search(rf"^\s+.*sub_{base + dabt + 88:X}\(\)", text, re.M), text
                    assert re.search(rf"\bu?int32_t sub_{base + dabt + 88:X}\(", text), text
                    assert "__builtin_trap" not in text and "__kvm_ex_table" in text, text
                assert entries[hyp]["size"] == 32, entries[hyp]
                for text in kernel_sources(neverd, opts, base + caller, output):
                    assert re.search(rf"^\s+sub_{base + hyp:X}\(\);", text, re.M), text
                    assert "__builtin_trap" not in text, text
                    assert "noreturn" in text.lower() or "__builtin_unreachable" in text, text
            for at, size in ((guest, 200), (guest + 40, 80), (guest + 120, 80)):
                assert entries[at]["name"] == f"sub_{base + at:X}", entries[at]
                assert entries[at]["size"] == size, entries[at]
            for text in kernel_sources(neverd, opts, base + guest, output):
                assert "__kvm_ex_table" in text and ".altinstructions" in text, text
                assert "eret" in text and "add x1, x2, #8" in text, text
            for at in (leave, enter):
                assert entries[at]["name"] == f"sub_{base + at:X}", entries[at]
        assert entries[leave]["size"] == enter - leave, entries[leave]
        assert entries[enter]["size"] == handler - enter, entries[enter]
        exit_name = f"sub_{base + leave:X}" if stripped else "__kvm_nvhe___host_exit"
        enter_name = f"sub_{base + enter:X}" if stripped else "__kvm_nvhe___host_enter"
        for text in kernel_sources(neverd, opts, base + leave, output):
            assert re.search(rf"\bvoid {exit_name}\((?:void)?\)", text), text
            for op in ("ldp x2, x3, [sp]", "stp x8, x9,", "ldp x29, x30,", "eret",
                       "dsb nsh", "isb", ".altinstructions"):
                assert op in text.lower(), text
            assert "__builtin_trap" not in text and text.count("__neverd_aarch64_code_") == 1, text
        for text in kernel_sources(neverd, opts, base + enter, output):
            assert re.search(rf"\bvoid {enter_name}\([^,)]*\*[^,)]*\)", text), text
            assert "mov x29, x0" in text and f"b __neverd_aarch64_code_{base + restore:x}" in text, text


def vector_state_sources(neverd, folder, tag, version, entries, *, check_extents=False):
    start = 0x2000
    for elf, base in ((False, 0x510000), (True, 0xA50000)):
        symbols = []
        bodies = []
        for i, (name, words, _) in enumerate(entries):
            at = 0x400 + i * 0x100
            body = ([BTI] if elf else []) + words
            assert len(body) <= 64
            symbols.append((name, 0x12, 1, at, len(body) * 4))
            bodies.append((at, body))
        labels = [(at, "T" + name) for name, _, _, at, _ in symbols]
        data = make_image(start, version=version, extra_symbols=labels)
        for at, words in bodies:
            struct.pack_into(f"<{len(words)}I", data, at, *words)
        path = folder / (tag + (".elf" if elf else ".Image"))
        path.write_bytes(linked_elf(data, start, base, extra_symbols=symbols) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        if check_extents:
            # A kallsyms gap is an upper bound. Only the complete macro
            # through RET belongs to this routine, not the alignment bytes.
            sizes = {int(f["addr"], 16) - base: f["size"] for f in json.loads(
                subprocess.check_output([neverd, "funcs", *opts, "--json"]))}
            for (at, body), (name, _, types) in zip(bodies, entries):
                if types is not None:
                    assert sizes[at] == 4 * len(body), (name, sizes[at], 4 * len(body))
        for (at, _), (name, _, types) in zip(bodies, entries):
            sources = kernel_sources(neverd, opts, base + at, folder / (tag + ".c"))
            for index, text in enumerate(sources):
                assert "__builtin_trap(" not in text, text
                # LLVM renames arguments. The plain C export retains the source names.
                if index == 0 and types and name.endswith(
                        ("sve_save_state", "sve_load_state", "sve_restore_state")):
                    first, second = ("sve_pffr", "fpsr") if name.startswith("__") else ("state", "pfpsr")
                    assert re.search(rf"void {name}\(void\* {first}, uint32_t\* {second}[,)]", text), text
                yield name, types, text


def check_sve_state_abi(neverd, folder):
    # The register restore leaves the old FPCR in X0. This is a temporary,
    # not an integer result. The next helper, RDVL, really does return X0.
    clear_p = [0x2518E400 | p for p in range(16)]
    restore = [
        0xD5381202, 0x9277D843, 0xAA010063, 0xEB02007F, 0x54000040, 0xD5181203,
        *(0xAD400400 | (i << 16) | (i << 11) | (2 * i) for i in range(15)),
        0xADCF7C1E, 0xB9402008, 0xD51B4428, 0xB9402408,
        0xD53B4400, 0xEB08001F, 0x54000040, 0xD51B4408,  # MRS X0, FPCR; CMP; B.EQ; MSR
        *clear_p, 0x25289000, RET,
    ]
    restore_name = "sve_load_from_fpsimd_state"
    declaration = re.compile(rf"void {restore_name}\(user_fpsimd_state\* \w+, uint64_t \w+\) \{{")
    functions = [(restore_name, restore, ("user_fpsimd_state*", "uint64_t")),
                 ("sve_get_vl", [0x04BF5020, RET], ()),
                 ("sme_get_vl", [0x04BF5820, RET], ())]
    for name, types, text in vector_state_sources(neverd, folder, "sve-state", "5.10.0", functions):
        if types:
            assert declaration.search(text), text
            assert "naked" in text and "mrs x0, FPCR" in text and "wrffr p0.b" in text, text
        else:
            assert re.search(rf"uint32_t {name}\((?:void)?\) \{{", text), text

    # A landing pad also exposes this name to the embedded bank pass.
    # Only the sole strong definition proves the public record type.
    at, base = 0x400, 0x510000
    path = folder / "binding-fpsimd.Image"
    opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
    for body in (restore, [BTI, *restore]):
        for binding, alias in (("T", False), ("t", False), ("W", False), ("T", True)):
            labels = [(at, binding + restore_name), (at + len(body) * 4, "Tnext_state")]
            if alias:
                labels.append((at, "tsecond_name"))
            data = make_image(0x2000, version="5.10.0", extra_symbols=labels)
            struct.pack_into(f"<{len(body) + 1}I", data, at, *body, RET)
            path.write_bytes(data)
            for text in kernel_sources(neverd, opts, base + at, folder / "binding-fpsimd.c"):
                if binding == "T" and not alias:
                    assert declaration.search(text), text
                else:
                    assert "user_fpsimd_state*" not in text, text
                assert "__builtin_trap" not in text and "naked" in text, text
                assert "mrs x0, FPCR" in text and "wrffr p0.b" in text, text


def check_vector_extent(neverd, folder, words):
    # A complete macro followed by unrelated words is not the same as a
    # macro whose final RET can be patched out, or an incomplete register bank.
    start, at, storage = 0x2000, 0x440, 0xE80
    size = 4 * len(words)
    bound = size + 8
    labels = [(at, "Tsve_flush_live"), (at + bound, "Tnext_helper")]
    path = folder / "vector-extent.Image"
    for case in ("plain", "alternative", "partial"):
        records = [(at + size - 4, storage, 9, 4)] if case == "alternative" else []
        data = make_image(start, extra_symbols=labels, extra_records=records)
        body = [*words, ISB, RET]
        if case == "partial":
            body[1] = NOP
        struct.pack_into(f"<{len(body)}I", data, at, *body)
        struct.pack_into("<I", data, storage, NOP)
        path.write_bytes(data)
        args = [neverd, "funcs", str(path), "--loader=binary", "--processor=aarch64", "--json"]
        sizes = {int(f["addr"], 16): f["size"] for f in json.loads(subprocess.check_output(args))}
        assert sizes[at] == (size if case == "plain" else bound), (case, sizes[at])


def check_vector_state_variants(neverd, folder):
    # The same release banner covers both sides of the FFR backport.
    # Z register offsets scale with VL; P register offsets scale with PL.
    def bank(load, vector):
        opcode = (0x85800000 if load else 0xE5800000) | (0x4000 if vector else 0)
        bias, count = (34, 32) if vector else (16, 16)
        return [opcode | (((i - bias) >> 3) & 63) << 16 | ((i - bias) & 7) << 10 | i
                for i in range(count)]

    save = bank(False, True) + bank(False, False)
    load = bank(True, True)
    read_ffr, write_ffr = 0x2519F000, 0x25289000
    save_tail = [0xE5800000, 0x85BE0000, 0xD53B4423, 0xB9000023, 0xD53B4403, 0xB9000423, RET]
    load_tail = [0x85800000, write_ffr, *bank(True, False),
                 0xB9400024, 0xD51B4424, 0xB9400424, 0xD51B4404, RET]
    set_vq = [0xD5381203, 0x9277D864, 0xAA020084, 0xEB03009F, 0x54000040, 0xD5181204]
    reset = [0x4EA01C00 | i << 16 | i << 5 | i for i in range(32)]
    reset.extend(0x2518E400 | p for p in range(16))
    pair = ("void*", "uint32_t*")
    old = [
        ("sve_save_state", [*save, read_ffr, *save_tail], pair),
        ("sve_load_state", [*set_vq, *load, *load_tail], (*pair, "uint64_t")),
        ("sve_flush_live", [0xB4000420, *reset, write_ffr, RET], ("uint64_t",)),
    ]
    new = [
        ("sve_save_state", [*save, 0xB4000062, read_ffr, 0x14000002, 0x2518E400, *save_tail],
         (*pair, "int32_t")),
        ("sve_load_state", [*load, 0xB4000062, *load_tail], (*pair, "int32_t")),
        ("sve_flush_live", [0xB4000421, *reset, 0x36000040, write_ffr, RET],
         ("uint8_t", "uint64_t")),
    ]
    # The guest macros can set X2 themselves. The caller-visible ABI changed
    # even though MOV X2, #1 still precedes both of the same transfers.
    hyp = [("__sve_save_state", [0xD2800022, *new[0][1]], pair),
           ("__kvm_nvhe___sve_restore_state", [0xD2800022, *new[1][1]], pair)]
    hyp_ffr = [(name, words, (*pair, "int32_t")) for name, words, _ in hyp]
    original_hyp = [("__kvm_nvhe___sve_save_state", old[0][1], pair),
                    ("__sve_restore_state", [*load, *load_tail], pair)]

    # RDSVL X2, #1; transfer ZA, then conditionally transfer ZT0.
    za = [0x04BF5822, 0x5280000C, 0xE1200000, 0x8B020000, 0x9100058C,
          0xEB0C005F, 0x54FFFF81, 0x34000041, 0xE13F8000, RET]
    original = [("sve_flush_live", [*reset, write_ffr, RET], ())]
    check_vector_extent(neverd, folder, original[0][1])
    new.append(("sme_save_state", za, ("void*", "int32_t")))
    restore_za = [*za[:2], 0xE1000000, *za[3:7], 0xB4000041, 0xE11F8000, RET]
    new.append(("sme_load_state", restore_za, ("void*", "int32_t")))
    unrelated = [("sve_flush_live", [0x52800540, RET], None)]  # MOV W0, #42
    variants = [("5.15.0", group) for group in (original, old, new, unrelated)]
    variants.extend([("5.10.0", original_hyp), ("6.6.0", hyp), ("6.9.0", hyp),
                     ("6.10.0", hyp_ffr), ("6.12.0", hyp_ffr),
                     ("6.6.0-android15-test", hyp), ("6.18.0-android17-test", hyp_ffr)])
    for index, (version, entries) in enumerate(variants):
        cases = vector_state_sources(neverd, folder, f"vector-{index}", version, entries,
                                     check_extents=True)
        for name, types, text in cases:
            if types is None:
                # A familiar spelling alone cannot erase an integer result.
                assert re.search(r"u?int(?:32|64)_t \w+\((?:void)?\) \{", text), text
                assert re.search(r"return (?:42|0x2A);", text), text
                continue
            expected = ", ".join(re.escape(t) + r" \w+" for t in types) or r"(?:void)?"
            assert re.search(rf"void {name}\({expected}\) \{{", text), text
            assert "naked" in text, text

    # Matching the physical registers does not authorize a declaration
    # for the opposite direction, or for an unknown common-kernel ABI.
    swapped = [(hyp[1 - i][0], words, None) for i, (_, words, _) in enumerate(hyp)]
    unconfirmed = [(name, words, None) for name, words, _ in hyp]
    for version, entries in (("6.12.0-android16-test", swapped),
                             ("6.10.0-android16-test", unconfirmed),
                             ("6.12.0-android15-test", unconfirmed)):
        cases = vector_state_sources(neverd, folder, "unconfirmed-" + version, version, entries)
        for name, _, text in cases:
            assert "naked" in text, text
            assert not re.search(rf"\bvoid {name}\(void\* \w+, uint32_t\* \w+", text), text


def check_nullary_kernel_calls(neverd, folder):
    # A path through an argument-free leaf must not turn the caller's X0
    # into a parameter even if the other path never calls anything.
    start, caller, callee = 0x2000, 0x140, 0x1C0
    for parent, leaf in (("arch_cpu_idle", "cpu_do_idle"),
                         ("mte_suspend_enter", "kasan_report_async"),
                         ("kvm_vgic_init_cpu_hardware", "__vgic_v3_init_lrs"),
                         ("kvm_vgic_init_cpu_hardware", "vgic_v2_init_lrs")):
        for elf, base in ((False, 0x420000), (True, 0x980000)):
            body = [PUSH_LR, 0xD53B4228, 0x34000048,  # MRS X8, DAIF; CBZ W8, +8
                    branch(caller + 12, callee) | 1 << 31, POP_LR, RET]
            symbols = [(parent, 0x12, 1, caller, len(body) * 4),
                       (leaf, 0x12, 1, callee, 12)]
            data = make_image(start, extra_symbols=[(at, "T" + name)
                              for name, _, _, at, _ in symbols])
            struct.pack_into(f"<{len(body)}I", data, caller, *body)
            struct.pack_into("<3I", data, callee, BTI, ISB, RET)
            path = folder / (leaf + (".elf" if elf else ".Image"))
            path.write_bytes(linked_elf(data, start, base, extra_symbols=symbols)
                             if elf else data)
            opts = [str(path)]
            if not elf:
                opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
            for text in kernel_sources(neverd, opts, base + caller, folder / "nullary.c"):
                assert re.search(rf"^void {parent}\((?:void)?\) \{{", text, re.M), text
                assert f"void {leaf}(void);" in text and f"{leaf}();" in text, text
                assert "__builtin_trap" not in text, text


def check_wait_helpers(neverd, folder):
    # The poll predicate returns a signed int. Finishing a wait writes
    # the wait slot but has no result. Both take just one record pointer.
    start, caller, check, finish = 0x2000, 0x140, 0x180, 0x1C0
    for elf, base in ((False, 0x520000), (True, 0x9A0000)):
        body = [BTI, 0xA9BF7BF3, 0xAA0003F3,  # STP X19, LR; MOV X19, X0
                branch(caller + 12, check) | 1 << 31,
                0xB9000A60, 0x91004260,  # STR W0, [X19,#8]; ADD X0,X19,#16
                branch(caller + 24, finish) | 1 << 31, 0xA8C17BF3, RET]
        symbols = [("poll_wait", 0x12, 1, caller, 4 * len(body)),
                   ("kvm_vcpu_check_block", 0x12, 1, check, 12),
                   ("finish_rcuwait", 0x12, 1, finish, 12)]
        data = make_image(start, extra_symbols=[(at, "T" + name)
                          for name, _, _, at, _ in symbols])
        struct.pack_into(f"<{len(body)}I", data, caller, *body)
        struct.pack_into("<3I", data, check, BTI, 0xB9400000, RET)  # LDR W0,[X0]
        struct.pack_into("<3I", data, finish, BTI, 0xF900001F, RET)  # STR XZR,[X0]
        path = folder / ("wait.elf" if elf else "wait.Image")
        path.write_bytes(linked_elf(data, start, base, extra_symbols=symbols) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        for entry in (caller, check, finish):
            for text in kernel_sources(neverd, opts, base + entry, folder / "wait.c"):
                assert "__builtin_trap" not in text, text
                if entry != finish:
                    assert re.search(r"\bint32_t kvm_vcpu_check_block\([^,()]*kvm_vcpu\s*\*[^,()]*\)", text), text
                if entry != check:
                    assert re.search(r"\bvoid finish_rcuwait\([^,()]*rcuwait\s*\*[^,()]*\)", text), text
                if entry == caller:
                    assert text.count("kvm_vcpu_check_block(") == 2, text
                    assert text.count("finish_rcuwait(") == 2, text


def check_wide_result_spill(neverd, folder):
    # An int declaration cannot supply X0[63:32]. A final W0 write on
    # every return path can. Keep a control with a wide load on one path.
    start, caller, callee = 0x2000, 0x140, 0x1C0
    name = "__kvm_nvhe___kvm_vcpu_run"
    for elf, base in ((False, 0x620000), (True, 0xA80000)):
        for narrow in (True, False):
            body = [0xA9BF7BF3, 0xAA0003F3,  # STP X19, LR, [SP, #-16]!; MOV X19, X0
                    branch(caller + 8, callee) | 1 << 31,
                    0xF9000660, 0xA8C17BF3, RET]  # STR X0, [X19, #8]; LDP; RET
            code = [BTI, 0xB4000060, 0xB9400000, RET,  # CBZ X0, +12; LDR W0, [X0]
                    0x12800000 if narrow else 0x92800000, RET]  # MOV W0/X0, #-1
            symbols = [("wide_spill", 0x12, 1, caller, len(body) * 4),
                       (name, 0x12, 1, callee, len(code) * 4)]
            data = make_image(start, extra_symbols=[(at, "T" + n)
                              for n, _, _, at, _ in symbols])
            struct.pack_into(f"<{len(body)}I", data, caller, *body)
            struct.pack_into(f"<{len(code)}I", data, callee, *code)
            path = folder / (f"spill-{int(narrow)}" + (".elf" if elf else ".Image"))
            path.write_bytes(linked_elf(data, start, base, extra_symbols=symbols)
                             if elf else data)
            opts = [str(path)]
            if not elf:
                opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
            for text in kernel_sources(neverd, opts, base + caller, folder / "spill.c"):
                assert f"int32_t {name}(" in text and text.count(f"{name}(") >= 2, text
                assert ("__builtin_trap" not in text) == narrow, (narrow, text)
                assert re.search(r"\+ (?:8|0x8)\b", text) and re.search(
                    r"\bu?int64_t\s*\*", text), text


def check_vgic_phys_state(neverd, folder):
    # The setters test a status in W0 for WARN_ON, then restore the frame.
    # Unlike the line-level getter they return nothing, even after WARN.
    start, setter, getter, status, chip, table = 0x1800, 0x400, 0x480, 0x500, 0x600, 0x800
    for elf, base, state in ((False, 0x730000, "pending"), (True, 0x930000, "active")):
        name = "vgic_irq_set_phys_" + state
        words = [BTI, PUSH_LR, 0xB9400800, 0x12000022,  # LDR W0,[X0,#8]; AND W2,W1,#1
                 0x52800001 | (int(state == "active") << 5), branch(setter + 20, chip) | 1 << 31,
                 0x35000060, POP_LR, RET, 0xD4210000, branch(setter + 40, setter + 28)]
        code = [(setter, name, words),
                (getter, "vgic_get_phys_line_level", [BTI, 0x39400800, RET]),
                (status, name + "_status", [BTI, PUSH_LR, branch(status + 8, chip) | 1 << 31,
                                            add_w0(7), POP_LR, RET]),
                (chip, "irq_set_irqchip_state", [BTI, 0x2A0203E0, RET])]
        labels = [(n, 0x12, 1, addr, 4 * len(body)) for addr, n, body in code]
        labels += [("__start___bug_table", 0x10, 1, table, 0),
                   ("__stop___bug_table", 0x10, 1, table + 8, 0)]
        data = make_image(start, extra_symbols=[
            (addr, ("T" if kind == 0x12 else "D") + n) for n, kind, _, addr, _ in labels])
        for addr, _, body in code:
            struct.pack_into(f"<{len(body)}I", data, addr, *body)
        struct.pack_into("<iH", data, table, setter + 36 - table, 1)
        path = folder / ("vgic-phys.elf" if elf else "vgic-phys.Image")
        path.write_bytes(linked_elf(data, start, base, extra_symbols=labels) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        for addr in (setter, getter, status):
            for text in kernel_sources(neverd, opts, base + addr, folder / "vgic-phys.c"):
                assert "__builtin_trap" not in text and "no recovered" not in text, text
                if addr == setter:
                    assert re.search(rf"\bvoid {name}\([^,)]*\*[^,)]*,\s*uint8_t \w+\)\s*\{{",
                                     text), text
                    assert text.count("irq_set_irqchip_state(") == 2, text
                    assert text.count("brk #0x800") == 1 and "__builtin_unreachable" not in text, text
                    # HighC can fall off the end of the void setter after
                    # the conditional WARN. No path may return the status.
                    assert not re.search(r"\breturn\b(?!\s*;)", text), text
                    assert "return;" in text or re.search(
                        r'brk #0x800"[^;]*;\s*\}\s*\}\s*\Z', text), text
                elif addr == getter:
                    assert re.search(r"\buint8_t vgic_get_phys_line_level\([^,)]*\*[^,)]*\)\s*\{",
                                     text), text
                else:
                    assert re.search(r"\breturn [^;]+;", text), text


def check_vgic_put(neverd, folder):
    # The blocking API was backported independently to the v2/v3 and v4
    # paths. All control images deliberately have the same Linux banner.
    start, caller, dispatch, v3, v4 = 0x2000, 0x140, 0x180, 0x1C0, 0x200
    for elf, base in ((False, 0x430000), (True, 0x990000)):
        for outer, inner in ((True, True), (False, True), (True, False), (False, False)):
            strings = bytearray(b"\0kvm_vcpu\0_Bool\0int\0")
            types = [1, 4 << 24, 8, 0, 2 << 24, 1,  # record and pointer
                     10, 1 << 24, 1, 0x04000008, 16, 1 << 24, 4, 0x01000020]

            def call(site, target):
                return branch(site, target) | 1 << 31

            # The middle call forwards W1 unchanged, or prepares a literal
            # for v4 even on a single-argument v3 entry.
            programs = [
                (caller, "vgic_caller", [PUSH_LR, 0x52800021 if outer else NOP,
                                          call(caller + 8, dispatch), POP_LR, RET], None),
                (dispatch, "kvm_vgic_put", [PUSH_LR, 0x12000021 if outer else NOP,
                                            call(dispatch + 8, v3), POP_LR, RET], outer),
                (v3, "vgic_v3_put", [PUSH_LR, 0x2A1F03E1 if inner and not outer else NOP,
                                     call(v3 + 8, v4), POP_LR, RET], outer),
                (v4, "vgic_v4_put", [BTI, 0x39000001 if inner else 0x3900001F,
                                     0x52800000, RET], inner),
            ]
            entries = [(name, 0x12, 1, at, len(words) * 4)
                       for at, name, words, _ in programs]
            # The first four BTF IDs are the types above. Each definition
            # contributes a FUNC_PROTO and one FUNC referring back to it.
            for i, (at, name, _, flag) in enumerate(programs[1:]):
                types.extend([0, 13 << 24 | (1 + flag), 4 if at == v4 else 0, 0, 2])
                if flag:
                    types.extend([0, 3])
                types.extend([len(strings), 12 << 24 | 1, 5 + 2 * i])
                strings.extend(name.encode() + b"\0")
            payload = struct.pack(f"<{len(types)}I", *types)
            table = (struct.pack("<HBB5I", 0xEB9F, 1, 0, 24, 0, len(payload),
                                 len(payload), len(strings)) + payload + strings)
            data = make_image(start, extra_symbols=[(at, "T" + name)
                              for name, _, _, at, _ in entries])
            for at, _, words, _ in programs:
                struct.pack_into(f"<{len(words)}I", data, at, *words)
            if elf:
                data = linked_elf(data, start, base, extra_symbols=entries, rodata=table,
                                  rodata_name=".BTF")
            else:
                data[0x1600:0x1600 + len(table)] = table
            ext = "elf" if elf else "Image"
            path = folder / f"vgic-put-{int(outer)}-{int(inner)}.{ext}"
            path.write_bytes(data)
            opts = [str(path)]
            if not elf:
                opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
            # Inspect each side of a call separately. Otherwise the body
            # can mask incorrect recovery when its caller is selected alone.
            for i, (at, name, _, flag) in enumerate(programs):
                for text in kernel_sources(neverd, opts, base + at, folder / "put.c"):
                    assert "__builtin_trap" not in text, (outer, inner, text)
                    if at != caller:
                        result = "int32_t" if at == v4 else "void"
                        param = r", uint8_t \w+" if flag else ""
                        assert re.search(rf"^{result} {name}\(kvm_vcpu\* \w+{param}\) \{{",
                                         text, re.M), (name, flag, text)
                    if at == v4:
                        continue
                    target, callee, _, forwarded = programs[i + 1]
                    result = "int32_t" if target == v4 else "void"
                    param = ", uint8_t" if forwarded else ""
                    assert f"{result} {callee}(kvm_vcpu*{param});" in text, text
                    call_args = re.findall(rf"^\s+{callee}\(([^;]+)\);", text, re.M)
                    assert len(call_args) == 1 and call_args[0].count(",") == forwarded, text
                    if at == v3 and inner:
                        assert ("blocking" if outer else "0") in call_args[0].split(",")[1], text


def check_vgic_state_calls(neverd, folder):
    # Branches into the register banks of these helpers do not make X1
    # another argument. The caller supplies the embedded CPU interface.
    start, caller, first = 0x500, 0x140, 0x1C0
    handler = "__kvm_nvhe_handle___kvm_vcpu_run"
    for elf, base, prefix in ((False, 0x640000, "__kvm_nvhe_"), (True, 0x990000, "")):
        names = [prefix + "__vgic_v3_" + suffix for suffix in
                 ("restore_state", "activate_traps", "deactivate_traps", "save_state")]
        words = [BTI, 0xA9BF7BF3, 0xAA0003F3]  # save X19/LR; MOV X19,X0
        labels = []
        for i, name in enumerate(names):
            at = first + i * 16
            labels.append((name, 0x12, 1, at, 16))
            words.append(0x91020260)  # add x0,x19,#0x80
            words.append(branch(caller + 4 * len(words), at) | 1 << 31)
        words.extend([0xA8C17BF3, RET])
        labels.extend([(handler, 0x12, 1, caller, len(words) * 4),
                       ("after_handler", 0x12, 1, caller + len(words) * 4, 4),
                       ("after_bank", 0x12, 1, first + len(names) * 16, 4)])
        data = make_image(start, extra_symbols=[(at, "T" + name)
                          for name, _, _, at, _ in labels])
        struct.pack_into(f"<{len(words) + 1}I", data, caller, *words, RET)
        for i in range(len(names)):
            struct.pack_into("<4I", data, first + i * 16,
                             BTI, 0xB9400008, 0xB9000408, RET)
        struct.pack_into("<I", data, first + len(names) * 16, RET)
        path = folder / ("vgic.elf" if elf else "vgic.Image")
        path.write_bytes(linked_elf(data, start, base, extra_symbols=labels) if elf else data)
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        for text in kernel_sources(neverd, opts, base + caller, folder / "vgic.c"):
            assert re.search(rf"\bvoid {handler}\([^,()]*kvm_cpu_context[^,()]*\)", text), text
            assert "__builtin_trap" not in text, text
            for name in names:
                assert re.search(rf"\bvoid {name}\([^,()]*vgic_v3_cpu_if[^,()]*\)", text), text
                assert re.search(rf"^\s+{name}\([^,;]+\);", text, re.M), text
        for text in kernel_sources(neverd, opts, base + first, folder / "vgic.c"):
            assert re.search(rf"\bvoid {names[0]}\([^,()]*vgic_v3_cpu_if[^,()]*\)", text), text
            assert "__builtin_trap" not in text, text


def check_vgic_lr_call(neverd, folder):
    """A caller-only export must distinguish the scalar LR writer from save_state."""
    start, caller, helper, table = 0x2000, 0x400, 0x600, 0xB00
    for elf, prefix in ((True, ""), (False, "__kvm_nvhe_")):
        base = 0xFFFFFFC004000000 if elf else 0x400000
        name = prefix + "__gic_v3_set_lr"
        for case in ("valid", "wrong-slot", "wrong-source", "write-w1", "write-w0"):
            # AND W8,W1,#15; ADRP/ADD; ADR; LDRSW [X9,X8,LSL #2]; ADD; BR.
            code = [0x12000C28, 0x90000009, 0x91000129 | (table << 10),
                    0x1000000A, 0xB8A8792B, 0x8B0B014A, 0xD61F0140]
            if case in ("write-w0", "write-w1"):
                code.insert(0, 0x2A0203E0 | int(case == "write-w1"))  # MOV Wd,W2
            anchor = len(code) - 4  # ADR
            offsets = [0] * 16
            # Deliberately non-monotone layout: only the authenticated slot
            # number selects the corresponding ICH_LR<n>_EL2 field.
            for i in range(16):
                slot = (7 * i + 5) % 16
                offsets[slot] = 4 * (len(code) - anchor)
                source = 1 if case == "wrong-source" and slot == 8 else 0
                code.extend([0xD51CCC00 | (slot << 5) | source, RET])
            if case == "wrong-slot":
                offsets[8], offsets[9] = offsets[9], offsets[8]
            call = [PUSH_LR, 0xB9400801, 0xF9400000,
                    branch(caller + 12, helper) | (1 << 31), POP_LR, RET]
            labels = [(prefix + "__vgic_v3_restore_state", 0x12, 1, caller, len(call) * 4),
                      (name, 0x12, 1, helper, len(code) * 4),
                      ("after_leaf", 0x12, 1, helper + len(code) * 4, 4)]
            data = make_image(start, extra_symbols=[(at, "T" + n)
                              for n, _, _, at, _ in labels])
            struct.pack_into(f"<{len(call)}I", data, caller, *call)
            struct.pack_into(f"<{len(code) + 1}I", data, helper, *code, RET)
            struct.pack_into("<16i", data, table, *offsets)
            path = folder / ("lr.elf" if elf else "lr.Image")
            path.write_bytes(linked_elf(data, start, base, extra_symbols=labels) if elf else data)
            opts = [str(path)]
            if not elf:
                opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
            for text in kernel_sources(neverd, opts, base + caller, folder / "lr.c"):
                proto = rf"\bvoid {name}\(uint64_t(?: \w+)?, int32_t(?: \w+)?\);"
                assert bool(re.search(proto, text)) == (case == "valid"), (case, text)
                if case == "valid":
                    assert re.search(rf"^\s+{name}\([^,;]+,[^;]+\);", text, re.M), text
                    assert "__builtin_trap" not in text, text


def check_smccc_register_pair(neverd, folder):
    # arm-smccc 1.2: two C pointers and eighteen physical inputs/results.
    # Verify the final transfer too, not just the trap or the first quartet.
    start, base, entry = 0x1800, 0x670000, 0x540
    output = folder / "smccc12.c"
    for elf, trap, prefix in ((False, "hvc", ""), (False, "smc", "__kvm_nvhe_"),
                              (True, "smc", ""), (True, "hvc", "__kvm_nvhe_")):
        name = prefix + "arm_smccc_1_2_" + trap
        words = [BTI] if prefix else []
        words.extend([0xA9BF4FE1, 0xAA0003F3])
        pairs = [(r << 15) | ((r + 1) << 10) | (19 << 5) | r for r in range(0, 18, 2)]
        words.extend(0xA9400000 | pair for pair in pairs)
        words.extend([0xD4000002 if trap == "hvc" else 0xD4000003, 0xF94003F3])
        words.extend(0xA9000000 | pair for pair in pairs)
        words.extend([0xA8C14FFF, RET])
        size = len(words) * 4
        labels = [(entry, "T" + name), (entry + size + 4, "Tafter_pair")]
        data = make_image(start, contexts=True, extra_symbols=labels,
                          symbol_prefixes=("Tarm_smccc_", "T__kvm_nvhe_"))
        path = folder / ("pair.elf" if elf else "pair.Image")
        opts = [str(path)]
        if not elf:
            opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
        for case in ("valid", "bad-pair", "patch"):
            body = words.copy()
            if case == "bad-pair":
                body[-3] ^= 2 << 10  # stores X19 instead of X17
            if case == "patch":
                record = start + CONTEXT_TABLE_OFFSET
                struct.pack_into("<i", data, record, entry + size - 12 - record)
            struct.pack_into(f"<{len(body) + 2}I", data, entry, *body, NOP, RET)
            path.write_bytes(linked_elf(data, start, base, contexts=True, extra_symbols=[
                (name, 0x12, 1, entry, size), ("after_pair", 0x12, 1, entry + size + 4, 4)
            ]) if elf else data)
            for text in kernel_sources(neverd, opts, base + entry, output):
                if case != "valid":
                    assert "arm_smccc_1_2_regs" not in text and "naked" not in text, text
                    continue
                assert "__attribute__((naked))" in text and "__builtin_trap" not in text, text
                assert re.search(rf"void {name}\([^,]*\*[^,]*,[^,]*\*[^,]*\)", text), text
                assert f"{trap} #" in text and "ldr x19, [sp]" in text, text
                for r in range(0, 18, 2):
                    for op in ("ldp", "stp"):
                        assert f"{op} x{r}, x{r + 1}, [x19" in text, text
                assert "ldp xzr, x19, [sp]" in text and '"ret' in text, text


def check_host_panic(neverd, folder):
    # The last two transfers land at two *different* labels in the host
    # restore. Neither landing point nor the parked callback is a C argument.
    start, base, leave = 0x2700, 0x680000, 0x800
    restore, handler = leave + 100, 0x400
    enter = restore + 76
    panic = enter + 12
    prefix = "__kvm_nvhe_"
    output = folder / "panic.c"
    for case in ("wrong-eret", "wrong-restore", "wrong-syndrome",
                 "wrong-frame", "wrong-argument", "flat", "elf"):
        elf = case == "elf"
        words = host_frame_words([BTI], [], restore, panic, restore)[:-1]
        words[(restore - leave) // 4 - 1] = branch(restore - 4, handler) | 1 << 31
        # Distinct from any real layout: address loads from a local pool,
        # with a signed callback record for the linked offset in X6.
        code = [BTI, 0xD28078BE, 0xD51C401E, 0x5800081E,
                0x90000006, 0xF94000C6, 0x8B0603DE,
                0xD2800006, 0xF2A00006, 0xF2C00006, 0xF2E00006, 0x8B0603DE,
                0xD51C403E, 0xAA0003FD, 0xD53C5200, 0xAA0303E4, 0xAA0203E3,
                0x90000006, 0xF94000C6, 0x8B060063, 0x90000005, 0x910000A6,
                0xD53CD045, 0x8B0500C6, 0x910000C6, 0xF94000C5,
                0xD53C6006, 0xD53C6087]
        if case == "wrong-syndrome":
            code[-2] = NOP
        elif case == "wrong-frame":
            code[-3] = 0xAA1F03FD  # mov x29, xzr after saving the context
        elif case == "wrong-argument":
            code[4] = 0x90000000  # adrp x0 before saving the context
        cbz = panic + len(code) * 4
        direct = enter - (16 if case == "wrong-eret" else 12)
        restored = restore + (12 if case == "wrong-restore" else 16)
        code.extend([0xB400001D | (((direct - cbz) // 4 & 0x7FFFF) << 5),
                     branch(cbz + 4, restored)])
        size = len(code) * 4
        symbols = [
            ("__host_exit", 0x12, leave, enter - leave),
            ("__host_enter_restore_full", 0, restore, 0),
            ("__host_enter_for_panic", 0, restore + 16, 0),
            ("__host_enter_without_restoring", 0, enter - 12, 0),
            ("__host_enter", 0x12, enter, panic - enter),
            ("__hyp_do_panic", 0x12, panic, size),
            ("next_helper", 0x12, panic + size + 8, 4),
        ]
        labels = [(a, ("T" if info else "t") + prefix + name)
                  for name, info, a, _ in symbols]
        data = make_image(start, contexts=True, extra_symbols=labels)
        struct.pack_into("<I", data, handler, RET)
        body = [*words, *code, NOP, NOP, RET]
        struct.pack_into(f"<{len(body)}I", data, leave, *body)
        record = start + CONTEXT_TABLE_OFFSET
        struct.pack_into("<iiHBB", data, record, panic + 28 - record,
                         handler - record - 4, 0x8001, 16, 0)
        path = folder / ("panic.elf" if elf else "panic.Image")
        opts = [str(path)]
        if elf:
            data = linked_elf(data, start, base, contexts=True, extra_symbols=[
                (prefix + name, info, 1, a, n) for name, info, a, n in symbols])
        else:
            opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
        path.write_bytes(data)
        if case.startswith("wrong-"):
            for text in kernel_sources(neverd, opts, base + panic, output):
                assert "naked" not in text, (case, text)
            continue
        funcs = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        sizes = {int(f["addr"], 16) - base: f["size"] for f in funcs}
        assert sizes.get(panic) == size, (case, sizes.get(panic))
        assert restore + 16 not in sizes and enter - 12 not in sizes, sizes
        for text in kernel_sources(neverd, opts, base + panic, output):
            assert "naked" in text and ".altinstructions" in text, text
            assert re.search(r"\b_Noreturn void __kvm_nvhe___hyp_do_panic\("
                             r"[^,)]*\*[^,)]*(?:, uint64_t \w+){3}\)\s*\{", text), text
            assert f"cbz x29, __neverd_aarch64_code_{base + direct:x}" in text, text
            assert f"b __neverd_aarch64_code_{base + restored:x}" in text, text
            assert "ldp x29" not in text and "neverd_exception_return" not in text, text
            assert "hpfar_el2" in text.lower() and "spsr_el2" in text.lower(), text


def check_forward_smc(neverd, folder):
    # Unlike arm_smccc_1_2_smc, this host stub updates one in/out context
    # through X18. Do not impose the generic four-output SMC convention.
    start, base, entry = 0x1800, 0x8A0000, 0x540
    name = "__kvm_nvhe___kvm_hyp_host_forward_smc"
    for case in ("wrong-base", "short", "patched", "raw", "elf"):
        elf = case == "elf"
        pairs = [(i << 15) | ((i + 1) << 10) | (18 << 5) | i
                 for i in range(0, 18, 2)]
        code = [0xAA0003F2, *(0xA9400000 | pair for pair in pairs),
                0xD4000003, *(0xA9000000 | pair for pair in pairs), RET]
        if case == "wrong-base":
            code[1] ^= 1 << 5
        if case == "short":
            code[-2] = NOP
        if elf:
            code.insert(0, BTI)
        size = 4 * len(code)
        data = make_image(start, contexts=True, extra_symbols=[
            (entry, "T" + name), (entry + size + 4, "Tnext_function")])
        struct.pack_into(f"<{len(code) + 2}I", data, entry, *code, NOP, RET)
        if case == "patched":
            record = start + CONTEXT_TABLE_OFFSET
            struct.pack_into("<i", data, record, entry + size - 8 - record)
        path = folder / ("host.elf" if elf else "forward.Image")
        opts = [str(path)]
        if elf:
            data = linked_elf(data, start, base, contexts=True,
                              extra_symbols=[(name, 0x10, 1, entry, size)])
        else:
            opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
        path.write_bytes(data)
        for text in kernel_sources(neverd, opts, base + entry, folder / "forward.c"):
            if case not in ("raw", "elf"):
                assert "naked" not in text, (case, text)
                continue
            assert "naked" in text and "__builtin_trap" not in text, text
            assert re.search(rf"void {name}\([^,)]*\*[^,)]*\)", text), text
            assert "_Noreturn" not in text, text
            assert "smc #" in text and "mov x18, x0" in text, text
            for reg in range(0, 18, 2):
                for op in ("ldp", "stp"):
                    assert f"{op} x{reg}, x{reg + 1}, [x18" in text, text


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--neverd", required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        folder = Path(directory)
        check_exception_bounds(args.neverd, folder)
        check_hyp_vector_tables(args.neverd, folder)
        check_hyp_vector_stubs(args.neverd, folder)
        check_trans_pgd_vectors(args.neverd, folder)
        check_hyp_stub_dispatch(args.neverd, folder)
        check_nvhe_host(args.neverd, folder)
        check_sve_state_abi(args.neverd, folder)
        check_vector_state_variants(args.neverd, folder)
        check_vgic_state_calls(args.neverd, folder)
        check_nullary_kernel_calls(args.neverd, folder)
        check_wide_result_spill(args.neverd, folder)
        check_wait_helpers(args.neverd, folder)
        check_vgic_lr_call(args.neverd, folder)
        check_vgic_phys_state(args.neverd, folder)
        check_vgic_put(args.neverd, folder)
        check_smccc_register_pair(args.neverd, folder)
        check_host_panic(args.neverd, folder)
        check_forward_smc(args.neverd, folder)


if __name__ == "__main__":
    main()
