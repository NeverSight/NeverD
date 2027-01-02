#!/usr/bin/env python3
"""The arm64 EFI handoff cannot fall into a neighbouring helper."""

import argparse
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from test_arm64_linux_alternatives import (
    AUTIASP, BTI, NOP, PACIASP, POP_LR, PUSH_LR, RET, branch, kernel_sources,
    linked_elf, make_image,
)


def check_efi_islands(neverd, folder, image, opt, caller):
    """A contiguous libstub interval can contain multiple uncalled routines."""
    start, before, base = caller - 0x80, caller + 0x40, 0x980000
    first = before + 8
    path = folder / "island.Image"
    for case in ("pair", "guard", "write-link", "alias", "copied-fp", "broken-frame",
                 "other-edge", "literal", "page-add", "page-load", "no-anchor",
                 "circular", "unreachable-bl", "false-guard", "bad-leaf",
                 "partial-frame", "padding", "called-ret"):
        data = bytearray(image)

        def put(at, *words):
            struct.pack_into(f"<{len(words)}I", data, at, *words)

        def bl(site, target):
            return branch(site, target) | 0x80000000

        put(opt + 16, start)
        put(before, 0x52800160, RET)
        # Private frame: the signed displacement is relative to FP, not SP.
        # The BL clobbers x0. Restore its signed low word through that slot.
        body = [0xD10103FF, 0xA9017BFD, 0x910043FD,
                0xB81FC3A0, bl(first + 16, before), 0xB89FC3A0,
                0xA9417BFD, 0x910103FF, RET]
        if case in ("guard", "false-guard"):
            # Early return before the signed frame.
            body = [0x34000100, PACIASP, PUSH_LR, 0x910003FD,
                    bl(first + 16, before), POP_LR, AUTIASP, RET,
                    0x52800020, RET]
            if case == "false-guard":
                body[0] = 0x34000020  # CBZ to fallthrough does not guard PAC.
                del body[-2:]
        elif case == "write-link":
            body[3] = 0xB9000BA0  # STR W0, [FP,#8] overlaps the saved LR.
        elif case == "alias":
            body[2] = 0x910083FD  # Not the saved pair's offset.
        elif case == "copied-fp":
            # MOV X9,FP; STR W0,[X9,#8] must not evade the saved-link check.
            body[3:5] = [0xAA1D03E9, 0xB9000920, bl(first + 20, before)]
        elif case == "broken-frame":
            body[7] = 0x910083FF
        elif case in ("padding", "called-ret"):
            body = [RET]
        put(first, *body)
        second = first + 4 * len(body)
        # Both return blocks must define a result independently.
        leaf = [0x71000C1F, 0x54000062, 0x52800040, RET,
                NOP if case == "bad-leaf" else 0x528000A0, RET]
        if case == "partial-frame":
            leaf = [PUSH_LR, 0, RET]
        put(second, *leaf)
        after = second + 4 * len(leaf)
        put(after, 0x11000400, RET)
        if case == "circular":
            # A call from the disputed interval cannot establish its far end.
            put(first + 16, bl(first + 16, after))
        put(start, PUSH_LR, bl(start + 4, before),
            NOP if case in ("no-anchor", "circular", "unreachable-bl") else bl(start + 8, after),
            POP_LR, branch(start + 16, caller))
        if case == "called-ret":
            put(start + 4, bl(start + 4, first))
        if case == "unreachable-bl":
            put(after + 8, bl(after + 8, after))
        if case == "other-edge":
            put(after + 8, branch(after + 8, first + 4))
        if case == "literal":
            put(after + 8, 0x58000000 | (((first - after) // 4 & 0x7FFFF) << 5))
        if case == "page-add":
            put(after + 8, 0x90000003, NOP, 0x91000064 | ((first & 0xFFF) << 10), 0xB9400080, RET)
        if case == "page-load":
            put(after + 8, 0x90000003, 0xB9400060 | ((first & 0xFFF) // 4 << 10), RET)
        path.write_bytes(data)
        opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
        sizes = {int(f["addr"], 16) - base: f["size"] for f in json.loads(
            subprocess.check_output([neverd, "funcs", *opts, "--json"]))}
        if case == "called-ret":
            assert first in sizes, sizes
            continue
        if case not in ("pair", "guard"):
            assert first not in sizes and not sizes.get(second), (case, sizes)
            continue
        assert sizes.get(first) == second - first, (case, sizes)
        assert sizes.get(second) == after - second, (case, sizes)
        assert not any(first < p < after and p != second for p in sizes), case
        for text in kernel_sources(neverd, opts, base + first, folder / "island.c"):
            assert "__builtin_trap" not in text, text
            assert f"sub_{base + before:X}(" in text.split("{", 1)[1], text
            assert f"sub_{base + second:X}" not in text, text
        for text in kernel_sources(neverd, opts, base + second, folder / "leaf.c"):
            assert "__builtin_trap" not in text and "arg0" in text, text
            # Optimized LLVMC may collapse both exits into a select.
            exits = re.findall(r"\breturn\s+([^;]+);", text)
            assert any(re.search(r"\b5\b", value) for value in exits), text
            assert any(re.search(r"\b2\b", value) for value in exits), text


def check_efi_callbacks(neverd, folder, image, opt, caller):
    """A private BL passes an unlabelled routine, not an integer or table."""
    start, helper, callback = caller - 0x80, caller + 0x80, caller + 0x140
    path = folder / "callback.Image"
    for case in ("register", "relaxed", "shared-site", "wrong-argument", "w-clobber",
                 "page-clobber", "bypass-add", "bypass-copy", "not-called",
                 "not-reachable", "bad-frame", "interior", "open-exit",
                 "saved-link", "live-link", "wrong-key"):
        data = bytearray(image)

        def put(at, *words):
            struct.pack_into(f"<{len(words)}I", data, at, *words)

        # The PE entry is the only root. The same address also occurs in
        # unreachable code in the negative control.
        put(opt + 16, caller if case == "not-reachable" else start)
        page = 0x90000003                        # adrp x3, current page
        add = 0x91000063 | ((callback & 0xFFF) << 10)
        if case == "relaxed":
            page = NOP
            add = 0x10000003 | ((callback - (start + 20)) // 4 << 5)
        put(start - 4, RET, BTI, PUSH_LR,
            0xB4000080 if case == "bypass-add" else NOP,
            page, 0x2A0103E3 if case == "page-clobber" else 0xF9400008,
            add, 0x2A0103E3 if case == "w-clobber" else 0xAA0103E0,
            branch(start + 28, helper) | 0x80000000, POP_LR, branch(start + 36, caller))
        # X21 is live across another call. The indirect site has to
        # receive this argument on every reaching path, not just one.
        put(helper, PUSH_LR, 0xA9BF57F4,
            0xB4000041 if case == "bypass-copy" else NOP,
            0xAA0203F5 if case == "wrong-argument" else 0xAA0303F5,
            branch(helper + 16, helper + 36) | 0x80000000,
            NOP if case == "not-called" else 0xD63F02A0,
            0xA8C157F4, POP_LR, RET, RET)
        if case == "interior":
            put(start + 8, 0xB4000000 | ((callback - start - 4) // 4 << 5))
        # No BTI/PAC and no pre-index frame marker. A cold arm after RET
        # jumps back to the same epilogue; a further RET is not in the body.
        put(callback - 4, RET, 0xD10103FF, 0xA9017BFD, 0x910043FD,
            0xB40000A0, 0x91000400, 0xA9417BFD,
            0x910083FF if case == "bad-frame" else 0x910103FF,
            RET, 0xD28000A0,
            0xD61F0000 if case == "open-exit" else branch(callback + 36, callback + 20),
            RET)
        if case == "saved-link":
            put(callback + 16, 0xF9000FE0)  # STR X0, [SP, #24] aliases saved LR
        elif case == "live-link":
            put(callback + 12, 0xA9417BFD, 0x910103FF, 0xAA0003FE, RET)
        elif case == "wrong-key":
            put(callback + 8, 0xA9417BFD, 0x910103FF, 0xD503233F, 0xD50323FF, RET)
        elif case == "shared-site":
            other = callback + 44
            put(start + 32, page, 0x91000063 | ((other & 0xFFF) << 10),
                branch(start + 40, helper) | 0x80000000, POP_LR, branch(start + 48, caller))
            put(other, 0xD10103FF, 0xA9017BFD, 0xA9417BFD, 0x910103FF, RET)
        path.write_bytes(data)
        base = 0x841000 if case == "relaxed" else 0x760000
        opts = [str(path), "--loader=binary", "--processor=aarch64", f"--load-base={base:#x}"]
        found = {int(f["addr"], 16) - base: f["size"] for f in json.loads(
            subprocess.check_output([neverd, "funcs", *opts, "--json"]))}
        if case not in ("register", "relaxed", "shared-site"):
            assert callback not in found, (case, found.get(callback))
            continue
        assert found.get(callback) == 40, (case, found.get(callback))
        for text in kernel_sources(neverd, opts, base + start, folder / "cb.c"):
            assert f"sub_{base + callback:X}" in text, (case, text)
            assert f"0x{base + callback:X}" not in text, (case, text)
        unit = subprocess.check_output(
            [neverd, "decompile", *opts, f"--func={base + start:#x}", "--callees"],
            text=True)
        assert f"neverd.entry: 0x{base + callback:X}" in unit, (case, unit)
        if case == "shared-site":
            assert found.get(other) == 20, found
            assert f"neverd.entry: 0x{base + other:X}" in unit, (case, unit)


def check_indirect_outputs(neverd, folder):
    """Output pointers consume registers, not additional overflow slots."""
    entry = 0xC00
    path = folder / "outputs.Image"
    for case, arity in (("pair", 4), ("three", 5), ("partial", 6), ("full", 10),
                        ("disjoint", 10), ("darwin", 6), ("flat", 6)):
        # A callback receives a context, a scalar and &slot[0], &slot[1].
        # The partial case passes &slot[2] instead of &slot[1]. Once X0-X7
        # are full the stores can also supply genuine overflow arguments.
        words = [0xD100C3FF, 0xA9027BFD, 0x910083FD,  # allocate 48; save FP, LR
                 0xF9400008, 0xF9400400, 0x528000A1,  # load callback, ctx; w1 = 5
                 0x910003E2, 0x910043E3 if case == "partial" else 0x910023E3]
        if case == "three":
            words.extend([0x910043E4, 0xF9000BFF])  # x4 = sp+16; [x4] = 0
        if case == "disjoint":
            # Two real zero arguments at SP, two distinct outputs above them.
            words[-2:] = [0x910043E2, 0x910063E3]  # x2 = sp+16; x3 = sp+24
        if case in ("full", "disjoint"):
            words.extend([0xD28000E4, 0xD2800105, 0xD2800126, 0xD2800147])
        words.extend([0xA9007FFF, 0xD63F0100,  # stp xzr,xzr,[sp]; blr x8
                      0xA94107E0 if case == "disjoint" else 0xA94007E0,
                      0x8B010000,  # return the sum of the two output words
                      0xA9427BFD, 0x9100C3FF, RET])
        # The same machine code in a plain file does not establish a
        # platform, even though the loader defaults to the SysV layout.
        data = bytearray(0x2000) if case == "flat" else make_image(
            0x2000, extra_symbols=[(entry, "Tinvoke"), (entry + len(words) * 4, "tend")])
        struct.pack_into(f"<{len(words)}I", data, entry, *words)
        path.write_bytes(data)
        platform = "darwin" if case == "darwin" else "auto"
        opts = [str(path), "--loader=binary", "--processor=aarch64", f"--platform={platform}"]
        for text in kernel_sources(neverd, opts, entry, folder / "outputs.c"):
            call = re.search(r"__neverd_aarch64_raw_call\(.+?\)\)\)\((.+)\);", text)
            assert call and "__builtin_trap" not in text, (case, text)
            # In this fixture only the function-pointer cast contains nested
            # commas. Check the actual arguments and the frame accesses too.
            args = call[1].split(",")
            assert len(args) == arity and "5" in args[1], (case, text)
            # The same frame can be spelled as fields, or as a word array
            # whose base decays to a pointer. Check the physical slots in
            # either form: two differently named aliases can still coincide.
            offsets = {"three": [0, 8, 16], "partial": [0, 16],
                       "disjoint": [16, 24]}.get(case, [0, 8])
            before, after = text[:call.start()], text[call.end():]
            for index, offset in enumerate(offsets, 2):
                slot = f"var_m{48 - offset:X}"
                arg = args[index].strip()
                if re.search(rf"&(?:\w+\.)?{slot}\)*$", arg):
                    continue
                assert re.fullmatch(rf"(?:\(u?int(?:64|ptr)_t\))*\(*{slot}\)*", arg), text
                array = re.search(r"\buint64_t var_m30\[(\d+)\];", before)
                assert array and offset // 8 < int(array[1]), text
                if offset:
                    assert f"*const {slot} = &var_m30[{offset // 8}];" in before, text
            if case in ("full", "disjoint", "darwin", "flat"):
                assert all(re.search(r"\b0\)?$", a) for a in args[-2:]), text
            assert before.count(" = 0;") >= 2 or "memset(" in before, text
            assert re.search(r"return [^;]*\+[^;]*;", after), text


def check_primary_offset(neverd, folder):
    """_text at VA zero is not a null integer in primary_entry - _text."""
    start, offset, primary = 0x4000, 0xC00, 0x2000
    data = make_image(start, extra_symbols=[(primary, "Tprimary_entry"),
                                            (primary + 12, "thelper"),
                                            (offset, "tentry_offset")])
    struct.pack_into("<II", data, 0, 0x91005A4D, branch(4, primary))
    struct.pack_into("<Q", data, 16, 0x6000)
    struct.pack_into("<6I", data, primary, 0x94000003, 0x94000003,
                     branch(primary + 8, primary + 20), RET, RET, RET)
    path = folder / "offset.Image"
    for scalar in (False, True):
        delta = primary - (offset + 12)
        struct.pack_into("<6I", data, offset, 0xD2800008 if scalar else 0x90000008,
                         0x91000108, NOP, 0x10000009 | ((delta >> 2 & 0x7FFFF) << 5),
                         0xCB080120, RET)
        path.write_bytes(data)
        for base in (0, 0x70400000):
            opts = [str(path), "--loader=binary", "--processor=aarch64",
                    f"--load-base={base:#x}"]
            for text in kernel_sources(neverd, opts, base + offset, folder / "offset.c"):
                body = text.rsplit("{", 1)[1]
                assert "primary_entry" in body and "__builtin_trap" not in body, text
                assert (" - " in body) != scalar, (base, scalar, text)
                if not scalar:
                    assert "_text" in body or "unk_" in body, text


def check_efi_handoff(neverd, folder):
    start, entry, caller, offset = 0x4000, 0x1000, 0x1800, 0xC00
    primary, flush = 0x600, 0x800
    for case in ("legacy", "range", "modern", "legacy-elf", "modern-elf",
                 "wrong-primary", "wrong-offset", "bad-branch", "bad-frame",
                 "missing-efi", "interior"):
        elf = case.endswith("-elf")
        base = 0xFFFFFFC004000000 if elf else 0x760000
        labels = [(entry - 0x200, "tinit_func"), (caller + 0x200, "tafter_stub"),
                  (flush, "Tcache_flush"), (primary, "Tprimary_entry")]
        if case == "interior":
            labels.append((entry + 4, "Tanother_entry"))
        data = make_image(start, extra_symbols=labels)

        def put(at, *words):
            struct.pack_into(f"<{len(words)}I", data, at, *words)

        def bl(at, target):
            return branch(at, target) | 0x80000000

        put(0, 0x91005A4D, branch(4, primary))
        put(primary, branch(primary, primary))
        put(flush, RET)
        pe = 0x100
        put(0x3C, pe)
        struct.pack_into("<4sHH12xHH", data, pe, b"PE\0\0", 0xAA64, 1, 160, 0x206)
        opt = pe + 24
        struct.pack_into("<H", data, opt, 0x20B)
        put(opt + 16, 0 if case == "missing-efi" else caller)
        struct.pack_into("<H", data, opt + 68, 10)
        struct.pack_into("<8sIIII12xI", data, opt + 160, b".text", 0x4000, 0x400,
                         0x4000, 0x400, 0x60000020)
        # Save the entry and FDT values before reusing W2 for the size.
        put(caller, PUSH_LR, 0xAA0103F4, 0xAA0203F3, 0x2A0003E2,
            0xAA1403E0, 0xAA1303E1, bl(caller + 24, entry), 0x52800A80, POP_LR, RET)
        legacy = case in ("legacy", "range", "legacy-elf", "wrong-primary", "bad-branch")
        if legacy:
            code = [0x180003E2, 0x8B020013, 0xAA0103F4, 0x180003A1]
            if case == "range":
                code.append(0x8B010001)
            site = entry + 4 * len(code)
            code += [bl(site, flush), 0xD508711F, 0x10000060,
                     0x100002E1 if case == "range" else 0x180002E1,
                     bl(site + 16, flush), 0xD5384240, 0xF100201F, 0x54000101,
                     0xD53C1000, 0x927FF800, 0x927DF800, 0xD5033FDF,
                     0xD51C1000, 0xD5033FDF, 0x14000007,
                     0xD5381000, 0x927FF800, 0x927DF800, 0xD5033FDF,
                     0xD5181000, 0xD5033FDF, 0xAA1403E0, 0xAA1F03E1,
                     0xAA1F03E2, 0xAA1F03E3, RET if case == "bad-branch" else 0xD61F0260]
            put(entry + 120, 84, primary + 4 if case == "wrong-primary" else primary, 0x5000)
        else:
            # primary_entry - _text, after relaxation of the second ADRP+ADD.
            delta = primary - (offset + 12) + (4 if case == "wrong-offset" else 0)
            put(offset, 0x90000008, 0x91000108, NOP,
                0x10000009 | ((delta >> 2 & 0x7FFFF) << 5), 0xCB080120, RET)
            code = [PACIASP, 0xA9BE7BFD, 0xA9014FF4, 0x910003FD,
                    0xAA0103F3, 0xAA0003F4, bl(entry + 24, offset),
                    0x8B000288, 0xAA1303E0, 0xAA1F03E1, 0xAA1F03E2,
                    0xAA1F03E3, RET if case == "bad-frame" else 0xD63F0100]
            put(entry + len(code) * 4, BTI, 0x52800AC0, RET)
        put(entry, *code)
        sym = [("__efistub_efi_enter_kernel", 0x10 if legacy else 0x12, 1, entry,
                len(code) * 4), ("__efistub_efi_boot_kernel", 0x12, 1, caller, 28),
               ("primary_entry", 0x12, 1, primary, 4), ("cache_flush", 0x12, 1, flush, 4)]
        path = folder / ("stub.elf" if elf else "stub.Image")
        path.write_bytes(linked_elf(data, start, base, extra_symbols=sym) if elf else data)
        opts = ([str(path)] if elf else [str(path), "--loader=binary",
                                         "--processor=aarch64", f"--load-base={base:#x}"])
        sizes = {int(f["addr"], 16) - base: f["size"] for f in json.loads(
            subprocess.check_output([neverd, "funcs", *opts, "--json"]))}
        if case not in ("legacy", "range", "modern", "legacy-elf", "modern-elf"):
            assert not sizes.get(entry), (case, sizes.get(entry))
            continue
        assert sizes.get(entry) == len(code) * 4, (case, sizes.get(entry))
        if case == "modern":
            # The libstub gap has no function symbols. X2-X4 can hold
            # earlier values at BL. Only the target's complete body can
            # distinguish these from a real fifth argument.
            probe, helper = caller + 0x80, caller + 0x140
            put(probe, PUSH_LR, 0xD2800AE4, 0xD2800AC3, 0xD2800AA2,
                0xD2800441, 0xD2800220, bl(probe + 24, helper), POP_LR, RET)
            for fifth in (False, True):
                put(helper, 0x8B010000, 0x8B040000 if fifth else NOP, RET)
                path.write_bytes(data)
                for text in kernel_sources(neverd, opts, base + probe, folder / "private.c"):
                    body = text.rsplit("{", 1)[-1]
                    call = re.search(rf"\bsub_{base + helper:X}\(([^;]*)\)", body)
                    assert call and "__builtin_trap" not in text, text
                    assert call[1].count(",") == (4 if fifth else 1), (fifth, text)
        for addr in (entry, caller):
            for text in kernel_sources(neverd, opts, base + addr, folder / "stub.c"):
                assert "__builtin_trap" not in text, (case, text)
                # Ordinary LLVMC calls materialize the unreachable edge;
                # the naked BR body must state it on the declaration.
                assert ("noreturn" in text.lower() or
                        ((addr != entry or not legacy) and "__builtin_unreachable" in text)), (
                            case, text)
                if addr == entry and legacy:
                    assert "br x19" in text and "sctlr_el1" in text.lower(), text
                if addr == entry and not legacy:
                    # HighC can end the transfer with a comma expression;
                    # LLVMC emits a separate unreachable statement.
                    assert re.search(r"\b__builtin_unreachable\(\)\)?;\s*\}\s*\Z", text), text
                    assert "entrypoint, fdt_addr, fdt_size" not in text, text
                if addr == caller:
                    assert "0x54" not in text and "return 84" not in text, text
        if case == "modern":
            check_efi_islands(neverd, folder, data, opt, caller)
            check_efi_callbacks(neverd, folder, data, opt, caller)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("neverd")
    with tempfile.TemporaryDirectory() as directory:
        neverd = parser.parse_args().neverd
        check_primary_offset(neverd, Path(directory))
        check_indirect_outputs(neverd, Path(directory))
        check_efi_handoff(neverd, Path(directory))
