#!/usr/bin/env python3
"""EL1 slot ownership, per-CPU VBAR dispatch and the KPTI alias."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from test_arm64_linux_alternatives import (
    CONTEXT_TABLE_OFFSET, ISB, NOP, REPLACEMENT_OFFSET, RET, TABLE_OFFSET, branch, kernel_sources,
    linked_elf, make_image,
)

VECTORS, HARDENED, TRAMP, EXIT = 0x800, 0x1800, 0x3000, 0x5000
START, DATA, BAD_STACK = 0x6800, 0x6000, 0x1000
DSB_NSH = 0xD503379F
ARRAYS = {VECTORS: ("vectors", 2048), HARDENED: ("__bp_harden_el1_vectors", 6144),
          TRAMP: ("tramp_vectors", 8192), EXIT: ("tramp_exit", 32)}


def objects(case):
    if not case.startswith("single"):
        return ARRAYS
    # Without BHB mitigation there is just the KPTI table and no BHB array.
    return {VECTORS: ARRAYS[VECTORS], TRAMP: ("tramp_vectors", 2048), EXIT: ARRAYS[EXIT]}


def overflow_slot(sp, target):
    delta = ((BAD_STACK - sp - 68) // 4) & 0x7FFFF
    return [0xD10543FF, 0x8B2063FF, 0xCB2063E0, 0x37700080, 0xCB2063E0,
            0xCB2063FF, branch(sp + 24, target), 0xD51BD040, 0xCB2063E0,
            0xD51BD060, 0x90000000, 0x910C001F, 0xD538D080, 0x8B2063FF,
            0xD53BD040, 0xCB2063E0, 0xF274CC1F, 0x54000001 | delta << 5,
            0xCB2063FF, 0xD53BD060, branch(sp + 80, target)]


def fixture(case, base):
    elf = case in ("elf", "single", "single-gap")
    symbols = [(name, 0x10, 1, at, size) for at, (name, size) in objects(case).items()]
    symbols.extend([("__bad_stack", 0x12, 1, BAD_STACK, 4),
                    ("after_exit", 0x12, 1, EXIT + 32, 4)])
    labels = [(at, ("t" if name.startswith("tramp") else "T") + name)
              for name, _, _, at, _ in symbols]
    labels += [(TRAMP, "T__entry_tramp_text_start")]
    if case.startswith("alias"):
        labels.append((DATA, "D__entry_tramp_data_start"))
    data = make_image(START, contexts=True, extra_symbols=labels)

    def put(at, *words):
        struct.pack_into(f"<{len(words)}I", data, at, *words)

    put(BAD_STACK, branch(BAD_STACK, BAD_STACK))
    for table, (_, size) in objects(case).items():
        for page in range(size // 2048):
            variant = 3 if table == TRAMP and size == 2048 else page
            for slot in range(16):
                at = table + page * 2048 + slot * 128
                if table == TRAMP and slot < 8:
                    continue  # .space, not an exception entry
                if table == VECTORS or slot < 8:
                    # Newer kernels can share the overflow arm outside the slot.
                    target = 0x400 + 4 * slot
                    put(target, RET)
                    if case.startswith("alias"):
                        # Inline VMAP_STACK checks: both normal exits must
                        # reach the same handler. EL0t also clears TPIDRRO.
                        ops = []
                        if slot >= 8:
                            ops = ([branch(0, 12), 0xD53BD07E, 0xD51BD07F] if slot < 12
                                   else [branch(0, 8), 0xAA1F03FE])
                        sp = at + 4 * len(ops)
                        put(at, *ops, *overflow_slot(sp, target))
                        continue
                    elif slot < 4:
                        ops = [0xD50040BF, 0xD10503FF]
                    elif slot < 8:
                        delta = ((BAD_STACK - at - 12) // 4) & 0x3FFF
                        ops = [0xD10503FF, 0x8B2063FF, 0xCB2063E0, 0x37700000 | delta << 5,
                               0xCB2063E0, 0xCB2063FF]
                    else:
                        ops = [branch(at, at + 8), 0xD53BD07E if slot < 12 else 0xAA1F03FE,
                               0xD10503FF]
                    put(at, *ops, branch(at + len(ops) * 4, target))
                    continue

                ops = [0xD51BD07E] if slot < 12 else []
                if variant == 0:  # BHB loop
                    ops += [0xD280041E, 0x14000001, 0xF10007DE, 0x54FFFFC1, DSB_NSH, ISB]
                elif variant == 2:
                    ops += [0xD50322DF, ISB]
                if table == TRAMP:
                    # The local BL pushes a dummy return address; execution
                    # resumes beyond B . before switching the kernel mapping.
                    ops += [0x94000002, 0x14000000, 0xD538203E, 0x91400BDE, 0x924FFBDE,
                            0xD518203E, *([NOP] * 6), ISB]
                load = at + len(ops) * 4
                if case.startswith("alias") and table == TRAMP:
                    # On the KPTI run-time alias the data page precedes the
                    # first vector page, unlike its location in the Image.
                    delta = ((TRAMP - load - 4) // 4) & 0x7FFFF
                    ops += [NOP, 0x1000001E | delta << 5, 0xD14007DE, 0x910003DE, 0xF94003DE]
                else:
                    ops.append(0x5800001E | ((DATA - load) // 4) << 5)
                if table == TRAMP:
                    ops += [0xF98003C9 | slot << 14, 0xD518C01E, ISB]
                if variant == 1:  # firmware alternative
                    ops += [0xA9BF07E0, 0xA9BF0FE2, 0x32013BE0, NOP, 0xA8C10FE2, 0xA8C107E0]
                put(at, *ops, 0x910003DE | (slot * 128 + 4) << 10, RET)

    put(EXIT, 0xD538203D, 0xD1400BBD, 0xB25003BD, 0xD518203D, 0xD538601D,
        0xD69F03E0, DSB_NSH, ISB, RET)
    # ERET does not fall through, but the trailing speculation barrier and
    # its SB replacement are still part of this independently mapped object.
    table, replacement = START + CONTEXT_TABLE_OFFSET, START + REPLACEMENT_OFFSET + 80
    put(replacement, 0xD50330FF, NOP)
    struct.pack_into("<iiHBB", data, table, EXIT + 24 - table,
                     replacement - table - 4, 47, 8, 8)
    link = base if elf else 0xFFFF800012000000
    struct.pack_into("<Q", data, DATA, link + VECTORS)
    if case == "alias-wrong-arm":
        # The last overflow return branches to a different slot's handler.
        pc = VECTORS + 15 * 128 + 88
        put(pc, branch(pc, 0x400))
    elif case == "bad-overflow":
        put(VECTORS + 7 * 128 + 12, 0x37700000)
    elif case == "bad-cleanup":
        put(VECTORS + 15 * 128, branch(0, 12))
    elif case == "bad-slot":
        put(HARDENED + 6144 - 128 + 12, 0x911813DE)
    elif case in ("bad-gap", "single-gap"):
        page = 1 if case == "bad-gap" else 0
        put(TRAMP + 2048 * page + 128, RET)
    elif case == "bad-bl":
        put(TRAMP + 8192 - 128, 0x94000003)
    elif case == "bad-pointer":
        struct.pack_into("<Q", data, DATA, link + VECTORS + 128)
    elif case == "bad-return":
        put(EXIT + 20, RET)
    elif case == "bad-patch":
        struct.pack_into("<i", data, table, TRAMP + 8192 - 8 - table)
    elif case == "bad-callback":
        # An arbitrary callback on the ADD/RET cannot be treated as BHB.
        last = HARDENED + 6144 - 128 + 12
        struct.pack_into("<iiHBB", data, table, last - table, BAD_STACK - table - 4,
                         0x8001, 4, 0)
    if elf:
        return linked_elf(data, START, base, contexts=True, extra_symbols=symbols)
    return data


def check_entry_handlers(neverd, folder):
    # The per-slot frame is local SYM_CODE, not STT_FUNC. Its call of
    # the matching C handler is followed by a shared exception return.
    names = {0: "el1t_64_sync", 5: "el1h_64_irq", 10: "el0t_64_fiq",
             15: "el0t_32_error"}
    kernel, user = 0x2200, 0x2400
    save = [0xA9000000 | (i << 15) | ((i + 1) << 10) | (31 << 5) | i
            for i in range(0, 30, 2)]
    restore = [0xD5034FDF, 0xD5184035, 0xD5184016, *(w | 0x400000 for w in save),
               0xF9407BFE, 0x910543FF, NOP, 0xD69F03E0, DSB_NSH, ISB]
    for case in ("raw", "elf", "wrong-slot", "wrong-callee", "wrong-exit",
                 "patch-tail", "wrong-dit", "bad-bank", "bad-restore", "bad-tpidr"):
        elf = case == "elf"
        base = 0x670000 if elf else 0x312040
        bodies = {kernel: ("ret_to_kernel", restore.copy()), user: ("ret_to_user", restore)}
        if case == "bad-restore":
            bodies[kernel][1][9] = NOP
        slots = {}
        for index in range(16):
            at = VECTORS + 128 * index
            target = 0x1200 + 128 * index if index in names else 0x400 + 4 * index
            prefix = [] if index < 8 else [branch(0, 8),
                                            0xD53BD07E if index < 12 else 0xAA1F03FE]
            origin = at + len(prefix) * 4 + 4
            slots[at] = ([*prefix, *overflow_slot(origin - 4, target)] if index == 15
                         else [*prefix, 0xD10543FF, branch(origin, target)])
            if index not in names:
                continue
            name, callee = names[index], 0x2700 + index * 8
            frame = ([NOP] if index == 15 else []) + ([0x2A0003E0] if index >= 12 else [])
            frame += [*save, 0x910003E0]  # MOV X0, SP
            site = target + 4 * len(frame)
            ret = user if index >= 8 else kernel
            if index == 15:
                if case == "wrong-slot":
                    slots[at][-1] = branch(origin, target + 4)
                if case == "wrong-exit":
                    ret = kernel
                if case == "bad-bank":
                    frame[8] = NOP
                last, call = target, site
            offset = 4 if index == 15 and case == "wrong-callee" else 0
            frame += [branch(site, callee + offset) | 1 << 31, branch(site + 4, ret)]
            bodies[target] = (name, frame)
            bodies[callee] = (name + "_handler", [RET])
        labels = [(VECTORS, "Tvectors"), (BAD_STACK, "t__bad_stack")]
        symbols = [("vectors", 0x10, 1, VECTORS, 2048), ("__bad_stack", 0, 1, BAD_STACK, 4)]
        for at, (name, words) in bodies.items():
            c_handler = name.endswith("_handler")
            labels += [(at, ("T" if c_handler else "t") + name),
                       (at + len(words) * 4, "tend_" + name)]
            symbols.append((name, 0x12 if c_handler else 0, 1, at, len(words) * 4))
        data = make_image(START, extra_symbols=labels)
        struct.pack_into("<I", data, BAD_STACK, branch(BAD_STACK, BAD_STACK))
        for at, words in slots.items():
            struct.pack_into("<32I", data, at, *words, *([0] * (32 - len(words))))
        for at, (_, words) in bodies.items():
            struct.pack_into(f"<{len(words)}I", data, at, *words)
        record, repl = START + TABLE_OFFSET, START + REPLACEMENT_OFFSET
        struct.pack_into("<II", data, repl, RET if case == "wrong-dit" else 0xD503415F,
                         RET if case == "bad-tpidr" else 0xD53CD040)
        change = call if case == "patch-tail" else last
        struct.pack_into("<iiHBB", data, record, change - record, repl - record - 4, 32, 4, 4)
        tpidr = VECTORS + 15 * 128 + 8 + 48
        struct.pack_into("<iiHBB", data, record + 12, tpidr - record - 12, repl - record - 12,
                         31, 4, 4)
        path = folder / ("handlers.elf" if elf else "handlers.Image")
        path.write_bytes(linked_elf(data, START, base, extra_symbols=symbols)
                         if elf else data)
        opts = [str(path)] if elf else [str(path), "--processor=aarch64", "--loader=binary",
                                        f"--load-base={base:#x}"]
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        sizes = {int(r["addr"], 16) - base: r["size"] for r in rows}
        if case not in ("raw", "elf"):
            rejected = kernel if case == "bad-restore" else last
            assert not sizes.get(rejected), (case, rejected, sizes.get(rejected))
            continue
        for at, (name, words) in bodies.items():
            if name.endswith("_handler"):
                continue
            assert sizes.get(at) == len(words) * 4, (case, name, sizes.get(at))
            for src in kernel_sources(neverd, opts, base + at, folder / "handler.c"):
                assert "naked" in src and "__builtin_trap" not in src, (case, name, src)
                if at in (kernel, user):
                    assert "eret" in src and "ldp x28, x29" in src, src
                else:
                    assert "stp x28, x29" in src and "bl " in src, src
                    if at == last:
                        assert ".altinstructions" in src and "0xd503415f" in src, src


def check(neverd, folder):
    check_entry_handlers(neverd, folder)
    for case, reject in (("raw", ()), ("elf", ()), ("single", ()),
                         ("single-gap", (TRAMP,)), ("alias", ()),
                         ("bad-overflow", (VECTORS,)), ("alias-wrong-arm", (VECTORS,)),
                         ("bad-cleanup", (VECTORS,)), ("bad-slot", (HARDENED,)),
                         ("bad-gap", (TRAMP,)), ("bad-bl", (TRAMP,)),
                         ("bad-pointer", (HARDENED, TRAMP)), ("bad-patch", (TRAMP,)),
                         ("bad-return", (EXIT,)), ("bad-callback", (HARDENED,))):
        elf = case in ("elf", "single", "single-gap")
        base = 0x730000 if elf else 0x610040
        path = folder / ("vectors.elf" if elf else "vectors.Image")
        path.write_bytes(fixture(case, base))
        opts = [str(path)]
        if not elf:
            opts.extend(("--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"))
        rows = json.loads(subprocess.check_output([neverd, "funcs", *opts, "--json"]))
        entries = {int(row["addr"], 16) - base: row["size"] for row in rows}
        if reject:
            for at in reject:
                assert not entries.get(at), (case, at, entries.get(at))
            continue
        for at, (name, size) in objects(case).items():
            assert entries.get(at) == size, (case, name, entries.get(at))
            assert not any(at < pc < at + size for pc in entries), (case, name)
            cfg = json.loads(subprocess.check_output(
                [neverd, "cfg", *opts, f"--func={base + at:#x}", "--json"]))
            starts = {int(block["start"], 16) - base - at for block in cfg["nodes"]}
            if at == TRAMP:
                assert all(pc % 2048 >= 1024 for pc in starts), starts
                # Dummy calls bypass the parked B ., but keep its bytes.
                ends = {int(node["end"], 16) - base - at: node["id"] for node in cfg["nodes"]}
                nodes = {node["id"]: int(node["start"], 16) - base - at for node in cfg["nodes"]}
                for page in range(size // 2048):
                    lead = (24, 0, 8, 0)[page] if size > 2048 else 0
                    for slot in range(8, 16):
                        bl = page * 2048 + slot * 128 + lead + (4 if slot < 12 else 0)
                        edges = [nodes[e["to"]] for e in cfg["edges"] if e["from"] == ends[bl + 4]]
                        assert edges == [bl + 8] and bl + 4 not in starts, (case, bl, edges)
            if at == VECTORS:
                assert {offset + 4 for offset in range(1024, 2048, 128)} <= starts, starts
            if at != EXIT:
                assert {pc for pc in range(0, size, 128)
                        if at != TRAMP or pc % 2048 >= 1024} <= starts, starts
            for src in kernel_sources(neverd, opts, base + at, folder / "vectors.c"):
                assert "naked" in src and "__builtin_trap" not in src, (case, name, src[:300])
                if at == EXIT:
                    assert "eret" in src and "far_el1" in src.lower(), src
                    assert ".altinstructions" in src and "0xd50330ff" in src, src
                    assert "b __neverd_aarch64_code_" not in src, src
                else:
                    assert "aligned(2048)" in src and "udf" not in src, name
                    if at == TRAMP:
                        assert src.count("bl .+8") == src.count("b .+0") == size // 256, name


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        check(sys.argv[1], Path(tmp))
