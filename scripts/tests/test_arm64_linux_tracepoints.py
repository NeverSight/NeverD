"""Check Android 12 source declarations and their use in flat and EFI Images."""

import argparse
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

from scripts.pack_android_gki_headers import (
    component_headers, configured_versions, declarations, public_declarations, source_definitions,
)
from scripts.tests.test_arm64_linux_alternatives import (
    BTI, NOP, POP_LR, PUSH_LR, REPLACEMENT_OFFSET, RET, TABLE_OFFSET, branch, make_image,
    scalar_btf, unlabelled_cfi_group, with_efi_stub, write_cfi_check,
)
from scripts.tests.test_arm64_linux_gki import image as export_image

ENTRY = 0x200
ITERATOR = "__traceiter_initcall_level"
LINK = 0xFFFF800012000000


def btf_callbacks():
    name = "__traceiter_width"
    for checked in (False, True):
        version = "6.12.3-android16-1" if checked else "5.10.3-android13-1"
        labels = []
        if checked:
            # Inline KCFI, direct iterator pointer, 72-byte descriptor prefix.
            code = [
                0xD503233F, 0xA9BE7BFD, 0xA9014FF4, 0x910003FD,
                0x90000008, 0xF9442514, 0xB40001D4,
                0x2A0103F3, 0xF9400288, 0xF9400680, 0x2A1303E1,
                0xB85FC110, 0x72800011, 0x72A00011, 0x6B11021F, 0x54000040,
                0xD4304500, 0xD63F0100, 0xF8418E88, 0xB5FFFEA8,
                0x2A1F03E0, 0xA9414FF4, 0xA8C27BFD, 0xD50323BF, RET]
            move, call, transfer = 7, 17, 10
        else:
            # Clang CFI slot, LDAR, paired target and context loads.
            code = [
                0xD503233F, 0xF800865E, 0xA9BE7BFD, 0xA9014FF4, 0x910003FD,
                0x90000008, 0x91000108 | (0x840 << 10), 0xC8DFFD14, 0xB40000F4,
                0x2A0103F3, 0xA9400288, 0x2A1303E1, 0xD63F0100, 0xF8418E88,
                0xB5FFFF88, 0xA9414FF4, 0x2A1F03E0, 0xA8C27BFD, 0xF85F8E5E,
                0xD50323BF, RET]
            move, call, transfer = 9, 12, 11
            labels = [(0x600, "T__cfi_jt_start"), (0x608, "t" + name + ".cfi_jt"),
                      (0x610, "T__cfi_jt_end")]
        records = [("int", 1 << 24, 4, 0x01000020), (0, 2 << 24, 0),
                   ("unsigned char", 1 << 24, 1, 8),
                   (0, 13 << 24 | 2, 1, "__data", 2, "level", 3),
                   (name, 12 << 24, 4)]
        table, btf = scalar_btf(records), 0xA00
        labels.extend([(ENTRY, "T" + name), (0x280, "Tother"),
                       (btf, "R__start_rodata"), (btf, "R__start_BTF"),
                       (btf + len(table), "R__stop_BTF"), (btf + len(table), "R__end_rodata")])
        data = make_image(0x1000, version=version, modern_kallsyms=True,
                          extra_symbols=labels, banner_offset=0x300)
        data[btf:btf + len(table)] = table
        struct.pack_into(f"<{len(code)}I", data, ENTRY, *code)
        struct.pack_into("<2I", data, 0x280, BTI, RET)
        struct.pack_into("<2I", data, 0x608, BTI, branch(0x60C, ENTRY))
        slot = ENTRY if checked else 0x608
        struct.pack_into("<10Q", data, 0x800, LINK + 0x900, 0, 0, 0, 0,
                         LINK + slot, 0, 0, 0, 0)
        data[0x900:0x906] = b"width\0"
        yield data, name, True
        # Keep the declaration and W input. Change the descriptor, copy,
        # argument position, record stride, or CFI proof in isolation.
        for offset, word in [(0x900, 0), (0x828, 0), (ENTRY + move * 4, 0x2A010033),
                             (ENTRY + transfer * 4, 0x2A1303E2),
                             (ENTRY + (call + 1) * 4, 0xF8410E88),
                             (ENTRY + (call - 1) * 4 if checked else 0x60C, NOP)]:
            bad = bytearray(data)
            struct.pack_into("<I", bad, offset, word)
            yield bad, name, False
        if not checked:
            # The 5.15 capability number is wrong on 5.10.
            for cap in (59, 20):
                patch = bytearray(data)
                record, replacement = 0x1000 + TABLE_OFFSET, 0x1000 + REPLACEMENT_OFFSET
                struct.pack_into("<iiHBB", patch, record, ENTRY + 28 - record,
                                 replacement - record - 4, cap, 4, 4)
                struct.pack_into("<I", patch, replacement, 0xF8BFC114)
                yield patch, name, cap == 59


def check_btf_callbacks(neverd):
    with tempfile.TemporaryDirectory() as folder:
        for index, (blob, name, accepted) in enumerate(btf_callbacks()):
            flat = ["--loader=binary", "--processor=aarch64", "--load-base=0x540000"]
            for data, flags, base in ((blob, flat, 0x540000), (with_efi_stub(blob), [], 0)):
                path = Path(folder) / f"callback-{index}-{base:x}"
                path.write_bytes(data)
                out = path.with_suffix(".c")
                subprocess.run([neverd, "fast-decompile", str(path), *flags, "--no-debug",
                                f"--func={base + ENTRY:#x}", "-o", str(out)], check=True)
                text = out.read_text(encoding="utf-8")
                heading = next(line for line in text.splitlines() if name + "(" in line)
                assert "level" in heading, (index, base, text)
                narrow = bool(re.search(r"\buint8_t (?:in_)?x1\b", heading))
                assert narrow == accepted, (index, base, heading)
    return 0


def image(release, extra=(), event="initcall_level", code=None, config=None):
    iterator = "__traceiter_" + event
    labels = [(ENTRY, "T" + iterator), (0x280, "Tother"),
              (0x600, "T__cfi_jt_start"), (0x608, "t" + iterator + ".cfi_jt"),
              (0x610, "T__cfi_jt_end")]
    size = 0x1000
    if config is not None:
        end = 0x1000 + len(config) + 32
        labels += [(0x1000, "R__start_rodata"), (end, "R__end_rodata")]
        size = (end + 4095) & ~4095
    data = make_image(size, version=release, modern_kallsyms=True,
                      extra_symbols=labels + list(extra), banner_offset=0x300)
    if config is not None:
        record = b"IKCFG_ST" + config + b"IKCFG_ED"
        data[0x1000:0x1000 + len(record)] = record
    # Save x1, load tracepoint.funcs, call each callback with its own
    # context and the saved x1, advance by one 24-byte record, return zero.
    code = code or [0xD503233F, 0xF800865E, 0xA9BE7BFD, 0xA9014FF4, 0x910003FD,
            0x90000008, 0x91000108 | (0x840 << 10), 0xC8DFFD14, 0xB40000F4,
            0xAA0103F3, 0xA9400288, 0xAA1303E1, 0xD63F0100, 0xF8418E88,
            0xB5FFFF88, 0xA9414FF4, 0x2A1F03E0, 0xA8C27BFD, 0xF85F8E5E,
            0xD50323BF, RET]
    struct.pack_into(f"<{len(code)}I", data, ENTRY, *code)
    struct.pack_into("<2I", data, 0x280, BTI, RET)
    struct.pack_into("<2I", data, 0x608, BTI, branch(0x60C, ENTRY))
    struct.pack_into("<9Q", data, 0x800, LINK + 0x900, 0, 0, 0, 0, LINK + 0x608, 0, 0, 0)
    data[0x900:0x900 + len(event) + 1] = event.encode("ascii") + b"\0"
    return data


def cases(release):
    yield image(release), ITERATOR, True
    yield image(release + "-other"), ITERATOR, False
    # Two strong names at the same entry establish neither a unique
    # label nor the tracepoint declaration.
    yield image(release, [(ENTRY, "Tother_alias")]), None, False
    yield image(release, [(0x800, "R__start_BTF")]), ITERATOR, False
    # LDAR x20, [x8] -> LDAPR x20, [x8] changes ordering only. A
    # different destination or base can change the callback chain.
    for site, new, accepted in [
            (ENTRY + 4 * 9, NOP, False), (0x60C, NOP, False),
            (ENTRY + 4 * 7, 0xF8BFC114, True),
            (ENTRY + 4 * 7, 0xF8BFC115, False),
            (ENTRY + 4 * 7, 0xF8BFC134, False)]:
        altered = image(release)
        record = 0x1000 + TABLE_OFFSET
        storage = 0x1000 + REPLACEMENT_OFFSET
        struct.pack_into("<iiHBB", altered, record, site - record, storage - record - 4,
                         59, 4, 4)
        struct.pack_into("<I", altered, storage, new)
        yield altered, ITERATOR, accepted
        if accepted:
            wrong_cap = altered.copy()
            struct.pack_into("<H", wrong_cap, record + 8, 58)
            yield wrong_cap, ITERATOR, False
            # A second patch to the same load may still change its result.
            overlap = altered.copy()
            second = record + 12
            struct.pack_into("<iiHBB", overlap, second, site - second, storage - second,
                             59, 4, 4)
            struct.pack_into("<I", overlap, storage + 4, NOP)
            yield overlap, ITERATOR, False
    for offset, mask in [(0x900, 1), (0x828, 8), (0x60C, 8),
                         (ENTRY + 4 * 9, 1 << 31),  # preserve only w1
                         (ENTRY + 4 * 11, 1 << 16),  # read another saved register
                         (ENTRY + 4 * 16, 1 << 16)]:  # return a different register
        other = image(release)
        struct.pack_into("<I", other, offset, struct.unpack_from("<I", other, offset)[0] ^ mask)
        yield other, ITERATOR, False


def iterator_cases(release, rows):
    yield from cases(release)
    common = [0xD503233F, 0xF800865E, 0xA9BD7BFD, 0xF9000BF5, 0xA9024FF4,
              0x910003FD, 0x90000008]
    end = [0xA9424FF4, 0xF9400BF5, 0x2A1F03E0, 0xA8C37BFD, 0xF85F8E5E,
           0xD50323BF, RET]
    event = "sched_overutilized_tp"
    if (event, "iPvPvb", 4, False) in rows:
        # The second argument must be normalized to a single bit.
        for save in [0x12000054, 0x12000454, 0x2A0203F4]:
            code = common + [0x91000108 | (0x840 << 10), 0xC8DFFD15, 0xB4000135,
                             0xAA0103F3, save, 0xA94002A8, 0xAA1303E1, 0x2A1403E2,
                             0xD63F0100, 0xF8418EA8, 0xB5FFFF68] + end
            yield image(release, event=event, code=code), "__traceiter_" + event, save == 0x12000054
    event = "android_rvh_rtmutex_prepare_setprio"
    if (event, "iPvPvPv", 0, True) in rows:
        # The restricted hook advances the record before loading the context.
        for step in [0x910062B5, 0x910042B5]:
            code = common + [0xF9400115 | ((0x840 // 8) << 10), 0xAA0203F3,
                             0xF84186A8, 0xAA0103F4, 0xF85F02A0, 0xAA1403E1,
                             0xAA1303E2, 0xD63F0100, 0xC8DFFEA8, step, 0xB5FFFF48] + end
            yield image(release, event=event, code=code), "__traceiter_" + event, step == 0x910062B5


def narrow_iterators(release, rows):
    event = "spmi_read_begin"
    if (event, "iPvhht", 0, False) not in rows:
        return
    name = "__traceiter_" + event
    signature = (r"\bint32_t " + name + r"\(void\s*\*[^,]*,\s*uint8_t [^,]+,"
                 r"\s*uint8_t [^,]+,\s*uint16_t [^,)]+\)")
    # Save w1..w3 without truncation. Only the matching descriptor and
    # the checked copy to each callback position establish byte widths.
    code = [0xD503233F, 0xF800865E, 0xA9BD7BFD, 0xA90157F6, 0xA9024FF4,
            0x910003FD, 0x90000008, 0x91000108 | (0x840 << 10), 0xC8DFFD16,
            0xB4000176, 0x2A0103F3, 0x2A0203F4, 0x2A0303F5, 0xA94002C8,
            0x2A1303E1, 0x2A1403E2, 0x2A1503E3, 0xD63F0100, 0xF8418EC8,
            0xB5FFFF48, 0xA9424FF4, 0xA94157F6, 0x2A1F03E0, 0xA8C37BFD,
            0xF85F8E5E, 0xD50323BF, RET]
    data = image(release, event=event, code=code)
    yield data, ENTRY, name, signature, True
    other = bytearray(data)
    other[0x900] ^= 1
    yield other, ENTRY, name, signature, False
    code[15] = 0x2A1303E2  # w2 now takes w1's saved copy.
    yield image(release, event=event, code=code), ENTRY, name, signature, False


def exported_iterator(release, rows, versions):
    event = "rwmmio_read"
    name = "__traceiter_" + event
    crc, namespace = versions.get(name, (0, ""))
    if not crc or namespace or (event, "iPvmhPv", 0, False) not in rows:
        return
    # The CRC supplies the public signature independently of the loop.
    # The saved W register alone does not prove an eight-bit callback.
    exports, versions, strings = 0x700, 0x710, 0x720
    labels = [(exports, "R__start_rodata"), (exports, "R__start___ksymtab"),
              (exports + 12, "R__stop___ksymtab"), (versions, "R__start___kcrctab"),
              (versions + 4, "R__stop___kcrctab"), (0x760, "R__end_rodata")]
    code = [0xD503233F, 0xF800865E, 0xA9BD7BFD, 0xA90157F6, 0xA9024FF4,
            0x910003FD, 0x90000008, 0x91000108 | (0x840 << 10), 0xC8DFFD16,
            0xB4000176, 0xAA0303F3, 0x2A0203F4, 0xAA0103F5, 0xA94002C8,
            0xAA1503E1, 0x2A1403E2, 0xAA1303E3, 0xD63F0100, 0xF8418EC8,
            0xB5FFFF48, 0xA9424FF4, 0xA94157F6, 0x2A1F03E0, 0xA8C37BFD,
            0xF85F8E5E, 0xD50323BF, RET]
    data = image(release, extra=labels, event=event, code=code)
    label = name.encode("ascii") + b"\0"
    struct.pack_into("<iii", data, exports, ENTRY - exports, strings - exports - 4,
                     strings + len(label) - exports - 8)
    struct.pack_into("<I", data, versions, crc)
    data[strings:strings + len(label) + 1] = label + b"\0"
    yield data, ENTRY, name, (r"\bint32_t " + name + r"\(void\s*\*[^,]*,\s*uint64_t [^,]+,"
                              r"\s*uint8_t [^,]+,\s*void\s*\*[^,)]+\)"), True



def public_cases(types, release):
    name, second = "__nla_reserve", "nla_reserve"
    crc, code = types.get(name, (0, ""))
    if code != "P6nlattrP7sk_buffii":
        return
    if types.get(second, (0, ""))[1] == code:
        for step in (4, 8):
            for version in (release, release + "-other"):
                group = unlabelled_cfi_group(step, "T" + second, version=version,
                                             first="T" + name, banner_offset=0x300)
                yield group, 0x240, "local_callback", version == release
            for other in ("t" + second, "T" + name, "Tunrelated"):
                group = unlabelled_cfi_group(step, other, version=release,
                                             first="T" + name, banner_offset=0x300)
                yield group, 0x240, "local_callback", False
    if crc:
        for version, label, extra, expected in [
                (crc, "T" + name, [], True), (crc ^ 1, "T" + name, [], False),
                (crc, "t" + name, [], False), (crc, "T" + name, [(ENTRY, "Talias")], False),
                (crc, "T" + name, [(0x608, "R__start_BTF")], False)]:
            data = export_image(version, symbol=label, name=name, release=release, extra=extra)
            yield data, ENTRY, name, expected


def unversioned_cases(build, release, types, direct):
    path = build / "kernel/config_data.gz"
    gzip_bytes = path.read_bytes()
    # Two opaque pointer signatures may agree on every register but
    # cannot supply the complete source types needed by a third body.
    pair = [n for n in direct if types[n] == (0, "iPvPv")]
    if len(pair) >= 2:
        for step in (4, 8):
            group = unlabelled_cfi_group(step, "T" + pair[1], version=release,
                                         first="T" + pair[0], banner_offset=0x300)
            yield group, 0x240, "local_callback", False
    name = "memcmp_pages"
    if types.get(name) != (0, "iP4pageP4page"):
        return
    # A non-exported function with two pointer arguments and a signed result.
    ro = 0x1000
    end = ro + 8 + len(gzip_bytes) + 24
    start = (end + 4095) & ~4095
    labels = [(ro, "R__start_rodata"), (end, "R__end_rodata")]
    cases = ("good", "release", "one-byte", "missing", "duplicate-config", "local",
             "alias", "duplicate-symbol", "btf", "argument", "end-marker", "local-copy",
             "partial-exports", "malformed-exports", "orphan-versions")
    if pair:
        cases += ("opaque",)
    for kind in cases:
        if kind == "opaque":
            name = pair[0]
        version = release + "-other" if kind == "release" else release
        extra = [(ENTRY, ("t" if kind == "local" else "T") + name)]
        if kind == "alias":
            extra.append((ENTRY, "Tother"))
        if kind in ("duplicate-symbol", "local-copy"):
            extra.append((0x280, ("t" if kind == "local-copy" else "T") + name))
        if kind == "btf":
            extra.append((ro + 8, "R__start_BTF"))
        # A damaged export table cannot prove that this label is private.
        if kind in ("partial-exports", "malformed-exports"):
            extra.append((ro + 8, "R__start___ksymtab"))
        if kind == "malformed-exports":
            extra.append((ro + 16, "R__stop___ksymtab"))
        if kind == "orphan-versions":
            extra.extend([(ro + 8, "R__start___kcrctab"),
                          (ro + 12, "R__stop___kcrctab")])
        data = make_image(start, version=version, modern_kallsyms=True,
                          extra_symbols=labels + extra, banner_offset=0x300)
        test = 0xB4000042 if kind == "argument" else 0xB4000040
        struct.pack_into("<5I", data, ENTRY, BTI, test, 0x52800020, 0x52800000, RET)
        struct.pack_into("<2I", data, 0x280, BTI, RET)
        record = b"IKCFG_ST" + gzip_bytes + b"IKCFG_ED"
        if kind != "missing":
            data[ro:ro + len(record)] = record
        if kind == "one-byte":
            data[ro + 8 + len(gzip_bytes) // 2] ^= 1
        if kind == "duplicate-config":
            data[end - 8:end] = b"IKCFG_ST"
        if kind == "end-marker":
            data[ro + len(record) - 1] ^= 1
        label = None if kind == "alias" else name
        yield data, ENTRY, label, kind in ("good", "opaque")


def alternative_owner_cases(release, config):
    # The alternative table publishes its owner before the main function walk.
    ro = 0x1000
    end = ro + len(config) + 32
    start = (end + 4095) & ~4095
    name = "memcmp_pages"
    for kind in ("good", "first", "second", "argument", "config", "alias", "local"):
        extra = [(ro, "R__start_rodata"), (end, "R__end_rodata"),
                 (ENTRY, ("t" if kind == "local" else "T") + name),
                 (0x280, "Tnext_body")]
        if kind == "alias":
            extra.append((ENTRY, "Tother"))
        data = make_image(start, version=release, modern_kallsyms=True,
                          extra_symbols=extra, banner_offset=0x300)
        test = 0xB4000042 if kind == "argument" else NOP
        struct.pack_into("<5I", data, ENTRY, BTI, test, NOP, 0x52800000, RET)
        struct.pack_into("<2I", data, 0x280, BTI, RET)
        record = b"IKCFG_ST" + config + b"IKCFG_ED"
        data[ro:ro + len(record)] = record
        if kind == "config":
            data[ro + 8] ^= 1
        site = ENTRY + {"first": 0, "second": 4}.get(kind, 8)
        table = start + TABLE_OFFSET
        storage = start + REPLACEMENT_OFFSET
        struct.pack_into("<iiHBB", data, table, site - table, storage - table - 4, 37, 4, 4)
        struct.pack_into("<I", data, storage, branch(storage, ENTRY + 16))
        yield data, ENTRY, name, kind == "good"


def source_cases(release, config):
    # Two independent checked groups. One has a typed anchor. The other
    # contains the entry under test, with no type label or public witness.
    suffix = "$" + "12abcdef" * 4
    other = "$" + "a2" * 16
    anchor = "check_preempt_curr_dl" + suffix
    target = "switched_to_dl"
    entry = 0x280
    for step in (4, 8):
        cases = ("ok", "untyped", "mismatch", "disjoint", "missing", "alias",
                 "config", "invalid-suffix", "wrong-unit", "second-suffix")
        if step == 8:
            cases += ("stride",)
        for kind in cases:
            local = target + (other if kind == "disjoint" else suffix)
            names = ["Tcall_first", "t" + anchor, "Tcall_last", "Tother_first",
                     "t" + local, "Toutside"]
            if kind == "wrong-unit":
                names[5] = "ttask_tick_fair" + suffix
            if kind == "second-suffix":
                names[5] = "ttask_tick_dl" + other
            ro = 0x1000
            end = ro + len(config) + 32
            symbols = [(0x400, "T__cfi_check"), (0x4B0, "t__cfi_check_fail"),
                       (0x600, "T__cfi_jt_start"), (0x600 + 7 * step, "T__cfi_jt_end"),
                       (ro, "R__start_rodata"), (end, "R__end_rodata")]
            if kind != "untyped":
                sig = "ii" if kind == "mismatch" else "vP2rqP11task_structi"
                symbols.append((0x600 + step, "t__typeid__ZTSF" + sig + "E_global_addr"))
            for i, name in enumerate(names):
                symbols.append((0x200 + 32 * i, name))
                symbols.append((0x600 + step * (i + 1), "t" + name[1:] + ".cfi_jt"))
            if kind == "alias":
                symbols.append((entry, "tother"))
            if kind == "invalid-suffix":
                symbols = [(a, n.replace(suffix, "$" + "a" * 31)) for a, n in symbols]
            data = make_image((end + 4095) & ~4095, version=release, modern_kallsyms=True,
                              extra_symbols=symbols, banner_offset=0x300)
            for i in range(len(names)):
                at, site = 0x200 + i * 32, 0x600 + step * (i + 1)
                struct.pack_into("<8I", data, at, BTI, *([NOP] * 6), RET)
                if step == 8 and not (i == 4 and kind == "stride"):
                    struct.pack_into("<I", data, site, BTI)
                    site += 4
                word = RET if i == 4 and kind == "missing" else branch(site, at)
                struct.pack_into("<I", data, site, word)
            write_cfi_check(data, step, 0x600 + step, True, 0x400, 0x4B0)
            write_cfi_check(data, step, 0x600 + 4 * step, True, 0x450, 0x4B0)
            record = b"IKCFG_ST" + config + b"IKCFG_ED"
            data[ro:ro + len(record)] = record
            if kind == "config":
                data[ro + 8] ^= 1
            # A conflicting or malformed label leaves a generated name.
            label = None if kind in ("alias", "invalid-suffix") else target
            yield data, entry, label, kind == "ok"


def internal_cases(release, config, external=True, result=True):
    # A typed jump slot identifies the scheduling unit. Ordinary local
    # functions have no slot. Prove their identity with a reached BL.
    suffix = "$" + "12abcdef" * 4
    anchor = "check_preempt_curr_dl" + suffix
    name = "check_preempt_equal_dl"
    start, middle = 0x800, 0x820
    ro = 0x1000
    end = ro + len(config) + 32
    kinds = ("call", "reverse", "chain", "suffix", "wrong-suffix",
             "isolated", "unreachable", "outside", "alias", "duplicate",
             "global", "untyped", "mismatch", "config", "argument",
             "elided", "replaced", "conditional")
    if external:
        kinds += ("public", "public-alias", "public-local", "public-duplicate", "wrong-unit")
    if result:
        kinds += ("read", "discard", "reset", "unreached")
    for kind in kinds:
        scalar = kind in ("read", "discard", "reset", "unreached")
        public = kind.startswith("public") or kind == "wrong-unit"
        label = "find_later_rq" if scalar else name
        if kind == "suffix":
            label += suffix
        if kind == "wrong-suffix":
            label += "$" + "aa" * 16
        labels = [(0x400, "T__cfi_check"), (0x4B0, "t__cfi_check_fail"),
                  (0x600, "T__cfi_jt_start"), (0x610, "T__cfi_jt_end"),
                  (ro, "R__start_rodata"), (end, "R__end_rodata"),
                  (start, ("T" if kind == "global" else "t") + label),
                  (middle, "t__dequeue_dl_entity"), (middle + 32, "Toutside")]
        if kind == "alias":
            labels.append((start, "tother"))
        if kind == "duplicate":
            labels.append((0x880, "t" + label))
        if public:
            key = "wb_workfn" if kind == "wrong-unit" else "init_dl_rq"
            labels += [(0x8a0, ("t" if kind == "public-local" else "T") + key),
                       (0x8c0, "Tend_of_body")]
            if kind == "public-alias":
                labels.append((0x8a0, "Tother"))
            if kind == "public-duplicate":
                labels.append((0x880, "T" + key))
        if kind != "untyped" and not public:
            sig = "ii" if kind == "mismatch" else "vP2rqP11task_structi"
            labels.append((0x604, "t__typeid__ZTSF" + sig + "E_global_addr"))
        for i, n in enumerate(("Tcall_first", "t" + anchor, "Tcall_last")):
            labels += [(0x200 + 32 * i, n), (0x604 + 4 * i, "t" + n[1:] + ".cfi_jt")]
        labels.append((0x260, "Tnext_body"))
        data = make_image((end + 4095) & ~4095, version=release, modern_kallsyms=True,
                          extra_symbols=labels, banner_offset=0x300)
        for i in range(3):
            site = 0x604 + 4 * i
            struct.pack_into("<I", data, site, branch(site, 0x200 + 32 * i))
        for at in (0x200, 0x220, 0x240, 0x260, start, middle, middle + 32, 0x880, 0x8a0, 0x8c0):
            struct.pack_into("<8I", data, at, BTI, *([NOP] * 6), RET)

        def call(at, dest):
            struct.pack_into("<6I", data, at + 4, PUSH_LR, 0xaa0003e9,
                             0xaa0103ea if at == start else NOP, 0x52800002,
                             branch(at + 20, dest) | 0x80000000, POP_LR)

        # mov x9, x0 and mov x10, x1. The compiled entry must read
        # both proposed inputs before their first definitions.
        struct.pack_into("<2I", data, start + 4, 0xaa0003e9, 0xaa0103ea)
        if kind == "elided":
            struct.pack_into("<I", data, start + 8, NOP)
        if kind == "replaced":
            struct.pack_into("<I", data, start + 4, 0xaa0003e1)  # mov x1, x0
        if kind == "conditional":
            struct.pack_into("<I", data, start + 4, 0xb4000040)  # cbz x0, +8
        if public:
            call(0x8a0, start)
        elif kind == "chain":
            call(0x220, middle)
            call(middle, start)
        elif kind == "reverse":
            call(start, 0x220)
        elif kind == "outside":
            call(0x240, start)
        elif kind not in ("suffix", "isolated"):
            call(0x220, start)
        if scalar:
            # The local function takes x0 and produces a word. Callers
            # may ignore the word or replace it before its first use.
            struct.pack_into("<I", data, start + 8, 0x52800020)  # mov w0, #1
            after = {"read": 0x2a0003e9, "reset": 0x52800000}.get(kind, NOP)
            struct.pack_into("<2I", data, 0x230, branch(0x230, start) | 0x80000000, after)
            if kind == "unreached":
                struct.pack_into("<I", data, 0x234, 0x2a0003e9)
        if kind in ("unreachable", "unreached"):
            struct.pack_into("<I", data, 0x224, RET)
        if kind == "argument":
            struct.pack_into("<I", data, start + 4, 0xB4000042)  # cbz x2
        write_cfi_check(data, 4, 0x604, True, 0x400, 0x4B0)
        record = b"IKCFG_ST" + config + b"IKCFG_ED"
        data[ro:ro + len(record)] = record
        if kind == "config":
            data[ro + 8] ^= 1
        accepted = kind in ("call", "reverse", "chain", "suffix", "public", "read")
        yield data, start, None if kind == "alias" else label, accepted


def weak_cases(release, config):
    ro = 0x1000
    end = ro + len(config) + 32
    for kind in ("good", "alias", "local", "unconfirmed", "config", "duplicate"):
        name = "memcmp_pages" if kind == "unconfirmed" else "free_initrd_mem"
        labels = [(ro, "R__start_rodata"), (end, "R__end_rodata"),
                  (ENTRY, ("t" if kind == "local" else "W") + name)]
        if kind == "alias":
            labels.append((ENTRY, "Wother"))
        if kind == "duplicate":
            labels.append((0x280, "T" + name))
        data = make_image((end + 4095) & ~4095, version=release, modern_kallsyms=True,
                          extra_symbols=labels, banner_offset=0x300)
        for at in (ENTRY, 0x280):
            struct.pack_into("<2I", data, at, BTI, RET)
        record = b"IKCFG_ST" + config + b"IKCFG_ED"
        data[ro:ro + len(record)] = record
        if kind == "config":
            data[ro + 8] ^= 1
        yield data, ENTRY, None if kind == "alias" else name, kind == "good"


def pointer_pair(name):
    # Check the rejected prototype under the actual synthesized label too.
    # The caller checks the exact address for each load base.
    label = re.escape(name) if name else r"sub_[0-9a-f]+"
    return r"\bint32_t " + label + r"\(void\s*\*[^,]*,\s*void\s*\*"


def checks(build, release, rows, config, headers):
    full = "CONFIG_IKCONFIG=y" in config and (build / "kernel/config_data.gz").is_file()
    types, direct = {}, []
    aliases = {}
    versions = configured_versions(build, config)
    public = list(public_declarations(build, config, full, aliases, versions))
    for name, crc, code, registers_only, namespace in public:
        types[name] = (crc, code)
        if registers_only:
            direct.append(name)
        if name == "jbd2_journal_stop" and namespace and code == "iPv":
            for space, version, accepted in ((namespace, crc, True), ("", crc, False),
                                             ("OTHER", crc, False), (namespace, crc ^ 1, False)):
                blob = export_image(version, symbol="T" + name, name=name, release=release,
                                    namespace=space)
                yield blob, ENTRY, name, r"\bint32_t jbd2_journal_stop\(void\s*\*", accepted
    if full:
        packed = (build / "kernel/config_data.gz").read_bytes()
        internal, owners = [], []
        source = {name: (code, unit, weak) for name, code, unit, weak in
                  source_definitions(build, config, aliases, public, internal, owners)}
        unit = source.get("check_preempt_curr_dl", (None, 0))[1]
        fair = source.get("task_tick_fair", (None, 0))[1]
        if (unit and fair and unit != fair and
                source["check_preempt_curr_dl"][0] == "vP2rqP11task_structi" and
                source.get("switched_to_dl") == ("vP2rqP11task_struct", unit, False) and
                source.get("task_tick_dl") == ("vP2rqP11task_structi", unit, False)):
            for blob, entry, name, accepted in source_cases(release, packed):
                signature = r"\bvoid\s+[\w$]+\(void\s*\*[^,]*,\s*void\s*\*"
                yield blob, entry, name, signature, accepted
        if (unit and source["check_preempt_curr_dl"][0] == "vP2rqP11task_structi" and
                ("check_preempt_equal_dl", "vP2rqP11task_struct", unit) in internal and
                ("__dequeue_dl_entity", "vP15sched_dl_entity", unit) in internal):
            external = (("init_dl_rq", "vP5dl_rq", unit) in owners and
                        types.get("init_dl_rq") == (0, "vP5dl_rq"))
            result = ("find_later_rq", "iP11task_struct", unit) in internal
            for blob, entry, name, accepted in internal_cases(release, packed, external, result):
                signature = (r"\bint32_t\s+\w+\(void\s*\*" if name == "find_later_rq" else
                             r"\bvoid\s+[\w$]+\(void\s*\*[^,]*,\s*void\s*\*")
                yield blob, entry, name, signature, accepted
        if (source.get("free_initrd_mem") == ("vmm", 0, True) and
                types.get("memcmp_pages") == (0, "iP4pageP4page") and
                "memcmp_pages" not in source):
            for blob, entry, name, accepted in weak_cases(release, packed):
                if name == "memcmp_pages":
                    signature = r"\bint32_t memcmp_pages\(void\s*\*[^,]*,\s*void\s*\*"
                else:
                    signature = r"\bvoid\s+\w+\(uint64_t [^,]+,\s*uint64_t "
                yield blob, entry, name, signature, accepted
        # initcall_t is a function pointer alias. Its declaration depends
        # on the build and must not apply to a different configuration.
        extended = declarations([*headers, *component_headers(build)], config, aliases)
        if (("initcall_start", "iPvPv", 0, False) in extended and
                not any(event == "initcall_start" for event, *_ in rows)):
            name = "__traceiter_initcall_start"
            signature = r"\bint32_t " + name + r"\(void\s*\*[^,]*,\s*void\s*\*"
            for data in (packed, None, packed[:-1] + bytes([packed[-1] ^ 1])):
                blob = image(release, event="initcall_start", config=data)
                yield blob, ENTRY, name, signature, data == packed
        if types.get("memcmp_pages") == (0, "iP4pageP4page"):
            for blob, entry, name, accepted in alternative_owner_cases(release, packed):
                signature = r"\bint32_t memcmp_pages\(void\s*\*[^,]*,\s*void\s*\*"
                yield blob, entry, name, signature, accepted
        for blob, entry, name, accepted in unversioned_cases(build, release, types, direct):
            yield blob, entry, name, pointer_pair(name), accepted
    for blob, iterator, accepted in iterator_cases(release, rows):
        yield blob, ENTRY, iterator, pointer_pair(iterator), accepted
    yield from narrow_iterators(release, rows)
    yield from exported_iterator(release, rows, versions)
    # Only the checked loop declares the target. Its local jump slot
    # carries no separate BTF declaration or type group.
    for blob, _, name, signature, accepted in narrow_iterators(release, rows):
        slot = name + ".cfi_jt"
        yield blob, 0x608, slot, signature.replace(name, name + r"[._]cfi_jt"), accepted
    for blob, entry, name, accepted in public_cases(types, release):
        signature = (r"\bvoid\s*\*\s*" + name +
                     r"\(void\s*\*[^,]+,\s*int32_t [^,]+,\s*int32_t ")
        yield blob, entry, name, signature, accepted


def check(neverd, build):
    trace = build / "source/include/trace"
    headers = [h for part in ("events", "hooks") for h in (trace / part).glob("*.h")]
    config = set((build / ".config").read_text(encoding="utf-8").splitlines())
    rows = declarations(headers, config)
    if ("initcall_level", "iPvPv", 0, False) not in rows:
        print("No explicit initcall_level event in this build.")
        return 77
    release = (build / "include/config/kernel.release").read_text(encoding="ascii").strip()
    with tempfile.TemporaryDirectory() as folder:
        for index, case in enumerate(checks(build, release, rows, config, headers)):
            blob, entry, name, signature, accepted = case
            flat = ["--loader=binary", "--processor=aarch64", "--load-base=0x540000"]
            for raw, flags, base in ((blob, flat, 0x540000), (with_efi_stub(blob), [], 0)):
                path = Path(folder) / f"trace-{index}-{base:x}"
                path.write_bytes(raw)
                for mode in ("decompile", "fast-decompile"):
                    out = path.with_suffix(f".{mode}.c")
                    subprocess.run([neverd, mode, str(path), *flags, "--no-debug",
                                    f"--func={base + entry:#x}", "-o", str(out)], check=True)
                    text = out.read_text(encoding="utf-8")
                    label = re.escape(name or f"sub_{base + entry:x}")
                    if name and name.startswith("check_preempt_equal_dl$"):
                        label = re.escape(name.split("$")[0]) + r"[$_]" + name.split("$")[1]
                    if name and name.endswith(".cfi_jt") and mode == "decompile":
                        label = re.escape(name.replace(".", "_"))
                    if name == "switched_to_dl":
                        label += r"[$_][0-9a-f]{32}"
                    assert re.search(label + r"\(", text), (mode, index, base, text)
                    assert bool(re.search(signature, text)) == accepted, (mode, index, base, text)
    return 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", required=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--build", type=Path)
    mode.add_argument("--btf", action="store_true")
    args = parser.parse_args()
    if args.btf:
        sys.exit(check_btf_callbacks(args.neverd))
    sys.exit(check(args.neverd, args.build))
