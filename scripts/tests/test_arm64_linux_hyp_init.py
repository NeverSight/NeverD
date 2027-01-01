#!/usr/bin/env python3
"""Linked and stripped nVHE boot vectors, CPU continuations and HVC reset."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from test_arm64_linux_alternatives import (
    ISB, NOP, RET, TABLE_OFFSET, branch, kernel_sources, linked_elf, make_image,
)


def check_hyp_init(neverd, folder):
    base, start, table, replacement = 0x840000, 0x3800, 0x1000, 0x2200
    eret = 0xD69F03E0

    def check(*, elf, modern, anonymous=False, fault=""):
        dispatch = table + 15 * 128 + (4 if modern else 8)
        core = dispatch + (56 if modern else 52)
        init = core + (16 if modern else 0)
        enter = init + 28
        resume, common = enter + 8, enter + 16
        stub = common + 60 + (4 if modern else 0)
        restart = stub + (4 if modern else 0)
        patch = restart + 68
        # A relaxed ADRP/ADD has its own NOP in front of ADR.
        address = patch + (24 if modern else 20)
        end = address + 24
        bodies = {table: ("__kvm_hyp_init", core - table),
                  init: ("___kvm_hyp_init", enter - init),
                  enter: ("kvm_hyp_cpu_entry", 8),
                  resume: ("kvm_hyp_cpu_resume", 8),
                  common: ("__kvm_hyp_init_cpu", stub - common),
                  stub: ("__kvm_handle_stub_hvc", end - stub)}
        if modern:
            bodies[core] = ("__kvm_init_el2_state", init - core)
        symbols = [("__hyp_idmap_text_start", 0x10, 1, table, 0),
                   ("__hyp_idmap_text_end", 0x10, 1, 0x2300, 0),
                   ("__hyp_text_start", 0x10, 1, 0x2300, 0)]
        if not anonymous:
            symbols.extend(("__kvm_nvhe_" + name, 0x10, 1, pc, size)
                           for pc, (name, size) in bodies.items())
            symbols += [("__kvm_nvhe___do_hyp_init", 0, 1, dispatch, 0),
                        ("__kvm_nvhe_reset", 0, 1, restart + 48, 0)]
        labels = [(at, ("T" if binding else "t") + name)
                  for name, binding, _, at, _ in symbols]
        data = make_image(start, extra_symbols=labels, version="6.6.0")

        def emit(pc, *values):
            struct.pack_into(f"<{len(values)}I", data, pc, *values)

        def call(pc, dst):
            return branch(pc, dst) | 1 << 31

        emit(table, *([NOP] * (15 * 32)))
        for slot in range(16):
            at = table + 128 * slot
            dest = dispatch if slot == 8 else (at if modern else dispatch - 4)
            emit(at, branch(at, dest))
        if not modern:
            emit(dispatch - 4, branch(dispatch - 4, dispatch - 4))
        emit(dispatch, 0xF100101F, 0x54000003 | ((stub - dispatch - 4) // 4 << 5))
        if modern:
            emit(dispatch + 8, 0x926FF800)
            emit(core, NOP, NOP, ISB, RET)
        emit(core - 44, 0xD2B8C003, 0xEB03001F, 0x54000060, 0x92800000, eret,
             0xAA0103E0, 0xAA1E03E3, call(core - 16, init), 0xAA0303FE, 0xD2800000, eret)
        literal = end + 16
        emit(init, 0xF9400C01, 0x9100003F, call(init + 8, core) if modern else NOP,
             ISB, 0x58000000 | ((literal - init - 16) // 4 << 5), 0xD51CC000, RET)
        emit(enter, 0xD2800021, branch(enter + 4, common), 0xD2800001, branch(resume + 4, common))
        emit(common, 0xAA0003FC, 0xAA0103FD, 0xD5384240, 0xF100201F, 0x54000080,
             0xD503205F, 0xD503207F, branch(common + 28, common + 20), 0xD50041BF, ISB)
        if modern:
            emit(common + 40, call(common + 40, core))
        emit(stub - 20, 0xAA1C03E0, call(stub - 16, init), 0xAA1D03E0,
             0x58000001 | ((literal + 8 - (stub - 8)) // 4 << 5), 0xD61F0020)
        struct.pack_into("<QQ", data, literal, base + table, base + start)
        if modern:
            emit(stub, 0xD503249F)
        emit(restart, 0xF100041F, 0x54000101, 0xD51C4021, 0xD2807920, 0xD51C4000,
             0xAA0203E0, 0xAA0303E1, 0xAA0403E2, 0x14000004, 0xF100081F,
             0x54000001 | ((end - 12 - restart - 40) // 4 << 5),
             0xAA1F03E0, 0xD2A618A5, 0xF2810605, ISB, 0xD51C1005, ISB)
        emit(patch, *([NOP] * ((address - patch) // 4)))
        emit(address, 0x10000005 | ((table - address) // 4 & 0x7FFFF) << 5,
             0xD51CC005, eret, 0xD2A175A0, 0xF2994220, eret)
        emit(replacement, 0xD2800005, 0xF2A00005, 0xD51C1105, ISB, NOP)
        record = start + TABLE_OFFSET
        struct.pack_into("<iiHBB", data, record, patch - record, replacement - record - 4, 45, 20, 20)
        if fault:
            pc, value = {"slot": (table + 128, branch(table + 128, dispatch)),
                         "padding": (table + 20, RET),
                         "vector-call": (core - 16, call(core - 16, enter)),
                         "early-exit": (init + 12, RET),
                         "resume": (resume + 4, branch(resume + 4, common + 4)),
                         "handoff": (stub - 4, RET),
                         "reset": (restart + 32, branch(restart + 32, patch)),
                         "bad-return": (end - 4, RET),
                         "overlap": (record + 4, init - record - 4)}[fault]
            emit(pc, value & 0xFFFFFFFF)
        path = folder / ("hyp.elf" if elf else "hyp.Image")
        if elf:
            data = linked_elf(data, start, base, extra_symbols=symbols)
        path.write_bytes(data)
        opts = [str(path)]
        if not elf:
            opts.extend(["--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"])
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        sizes = {int(r["addr"], 16) - base: r["size"] for r in rows}
        if fault:
            assert sizes.get(table) != core - table and sizes.get(enter) != 8, (fault, sizes)
            return
        for pc, (name, size) in bodies.items():
            assert sizes.get(pc) == size, (name, sizes.get(pc), size)
        assert not set(range(table, end, 4)).intersection(sizes).difference(bodies), sizes
        for pc in (table, enter, resume, common, stub):
            for text in kernel_sources(neverd, opts, base + pc, folder / "hyp.c"):
                assert "naked" in text and "__builtin_trap" not in text, (pc, text)
                if pc == table:
                    assert "aligned(2048)" in text and text.count("eret") >= 2, text
                elif pc in (enter, resume):
                    assert f"__neverd_aarch64_code_{base + common:x}" in text, text
                elif pc == stub:
                    assert ".altinstructions" in text and text.count("eret") >= 2, text

    for modern in (False, True):
        check(elf=False, modern=modern, anonymous=not modern)
        check(elf=True, modern=modern)
    for fault in ("slot", "padding", "vector-call", "early-exit", "resume", "handoff",
                  "reset", "bad-return", "overlap"):
        check(elf=False, modern=True, fault=fault, anonymous=True)
        check(elf=True, modern=False, fault=fault)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        check_hyp_init(sys.argv[1], Path(directory))
