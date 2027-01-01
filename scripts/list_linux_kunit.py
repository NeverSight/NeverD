#!/usr/bin/env python3
"""List static KUnit suites and cases from a Linux module without running it."""
from __future__ import annotations

import argparse
from bisect import bisect_left, bisect_right
from collections import defaultdict
import ctypes
from functools import cache
import json
from pathlib import Path
import sys

if __package__:
    from .linux_driver_callbacks import (
        ABSOLUTE, STT_FUNC, STT_NOTYPE, data_location, pointer_relocation, pointer_target,
        relocation_symbol, static_data, static_name,
    )
else:
    from linux_driver_callbacks import (
        ABSOLUTE, STT_FUNC, STT_NOTYPE, data_location, pointer_relocation, pointer_target,
        relocation_symbol, static_data, static_name,
    )

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "pluginsdk/python"))
from neverd_plugin import Session, NeverDError
from neverd_plugin.ffi import HostAPI


MARKERS = (".kunit_test_suites", ".kunit_init_test_suites")
SUITE = {
    "name": (),
    "suite_init": ("int32_t (*)(struct kunit_suite *)",),
    "suite_exit": ("void (*)(struct kunit_suite *)",),
    "init": ("int32_t (*)(struct kunit *)",),
    "exit": ("void (*)(struct kunit *)",),
    "test_cases": ("struct kunit_case *",),
}
CASE = {
    "run_case": ("void (*)(struct kunit *)",),
    "name": ("const char *",),
    "generate_params": ("const void *(*)(const void *, char *)",
                        "const void *(*)(struct kunit *, const void *, char *)"),
}
PARAM = {"param_init": SUITE["init"], "param_exit": SUITE["exit"]}


def struct_fields(record, name, width, keys):
    """Locate unique, byte-addressable, non-overlapping fields in a BTF structure."""
    size = record["size"]
    if (record["origin"] != "btf" or record["name"] != name or record["kind"] != "struct" or
            not record["defined"] or not 0 < size <= 65536 or size % width):
        raise ValueError(f"invalid BTF layout for {name}")
    members = record["members"]
    fields = {}
    for key in keys:
        matches = [m for m in members if m["name"] == key]
        if len(matches) != 1:
            raise ValueError(f"expected one BTF field for {name}.{key}")
        field = matches[0]
        off, n = field["offset"], field["size"]
        if (field["kind"] != "field" or field["bitOffset"] != off * 8 or
                n <= 0 or not 0 <= off <= size - n or
                any(off < f["offset"] + f["size"] and f["offset"] < off + n
                    for f in fields.values())):
            raise ValueError(f"invalid BTF field for {name}.{key}")
        fields[key] = field
    return size, fields


def layout(session, name, width):
    """Require BTF fields with the C types and widths that we read."""
    record = session.local_type(name)
    required = SUITE if name == "kunit_suite" else CASE
    if name == "kunit_case" and any(m["name"] in PARAM for m in record["members"]):
        required = {**CASE, **PARAM}
    size, fields = struct_fields(record, name, width, required)
    for key, types in required.items():
        field = fields[key]
        n = field["size"]
        valid = (n == width and field["offset"] % width == 0 and field["type"] in types if types
                 else field["type"] == f"const char [{n}]")
        if not valid:
            raise ValueError(f"invalid BTF field for {name}.{key}")
    return size, fields


def inventory(session, kernel=None):
    """Inspect one loaded module. Resolve split BTF only when a suite is present."""
    arch = session.architecture
    metadata = session.headers.get("linux_module")
    if arch not in ABSOLUTE or session.format != "ELF" or not metadata:
        raise ValueError("expected an i386, x86-64 or arm64 Linux ELF module")
    sections = session.sections
    markers = [s for s in sections if s["name"] in MARKERS and s["size"]]
    if not markers:
        return {"arch": arch, "suites": []}
    kind = metadata.get("btf_kind")
    if kind in ("split", "distilled") and kernel is None:
        # SDK callers may have already paired the module with a base.
        try:
            session.local_type("kunit_case")
        except NeverDError as error:
            raise ValueError("split module BTF requires --kernel with the matching image") from error
    if kernel is not None and kind != "standalone":
        session.load_split_btf(kernel)
    return _registered(session, arch, sections, markers)


def _registered(session, arch, sections, markers):
    width = ABSOLUTE[arch][0]
    suites = []
    result = {"arch": arch, "suites": suites}
    suite_size, suite_fields = layout(session, "kunit_suite", width)
    case_size, case_fields = layout(session, "kunit_case", width)
    symbols = session.symbols
    objects = {s["name"]: s for s in symbols}
    imports = set()

    # Only relocations into initialized data can cover a registration,
    # a case or a string. Keep duplicates and partial overlaps for validation.
    data_sections = {s["name"] for s in sections if s["flags"] in ("R--", "RW-")}
    by_section = defaultdict(list)
    for r in session.relocations:
        if r.get("target_section") in data_sections:
            by_section[r["target_section"]].append(r)

    def offset(r):
        return int(r["addr"], 0)

    for rows in by_section.values():
        rows.sort(key=offset)

    def overlapping(section, start, size):
        rows = by_section.get(section, ())
        first = bisect_right(rows, start - width, key=offset)
        return rows[first:bisect_left(rows, start + size, key=offset)]

    def references(obj):
        section, start = data_location(obj, sections, "KUnit")
        return overlapping(section, start, obj["size"])

    def stored(obj, role, ranges):
        table = {"sections": sections, "relocs": references(obj)}
        return static_data(arch, obj, role, table.__getitem__, session.read, ranges)

    @cache
    def imported_symbols():
        return {s["name"] for s in session.linux_module_imports["imports"]}

    def pointer(obj, field, *, data=False, optional=False):
        role = "object" if data else "callback"
        r = pointer_relocation(arch, obj, field, sections, references(obj), role, optional)
        if r is None:
            return None
        if not data and not r.get("symbol_section"):
            # Shared parameter generators can be provided by kunit.ko.
            addend = r.get("implicit_addend" if arch == "x86" else "addend")
            symbol = r["symbol"]
            if (addend != 0 or "symbol_value" in r or not symbol or
                    r.get("symbol_type") not in (STT_FUNC, STT_NOTYPE) or
                    symbol not in imported_symbols()):
                raise ValueError(f"invalid external callback in {obj['name']}")
            imports.add(symbol)
            return symbol
        return relocation_symbol(arch, obj["name"], r, symbols, sections, data=data)

    def callbacks(row, obj, raw, fields):
        for key, field in fields.items():
            if key in ("name", "test_cases"):
                continue
            target = pointer(obj, field, optional=key != "run_case")
            off = field["offset"]
            if target:
                row[key] = target
            elif any(raw[off:off + width]):
                raise ValueError(f"non-null {key} without a relocation in {obj['name']}")

    def case_name(obj):
        # String literals often use a section symbol plus an interior offset.
        r = pointer_relocation(arch, obj, case_fields["name"], sections, references(obj),
                               "case name")
        section, delta = pointer_target(arch, obj["name"], r, sections, data=True)
        addr = int(section["va"], 0) + delta
        size = min(4096, min(section["size"], section["file_sz"]) - delta)
        raw = session.read(addr, size)
        if len(raw) != size:
            raise ValueError(f"incomplete case name in {obj['name']}")
        name = static_name(raw, "KUnit case")
        if overlapping(section["name"], delta, raw.index(0) + 1):
            raise ValueError(f"relocated case name in {obj['name']}")
        return name

    def cases(array):
        if not array["size"] or array["size"] % case_size:
            raise ValueError(f"invalid kunit_case array size in {array['name']}")
        rows = []
        for pos in range(0, array["size"], case_size):
            obj = dict(name=f"{array['name']}[{len(rows)}]", size=case_size,
                       addr=hex(int(array["addr"], 0) + pos))
            last = pos + case_size == array["size"]
            raw = stored(obj, "KUnit case", [(0, case_size)] if last else [])
            if last:
                if any(raw):
                    raise ValueError(f"missing KUnit terminator in {array['name']}")
                break
            row = {"name": case_name(obj)}
            callbacks(row, obj, raw, case_fields)
            rows.append(row)
        return rows

    for section in markers:
        marker = dict(name=section["name"], addr=section["va"], size=section["size"])
        if marker["size"] % width:
            raise ValueError(f"incomplete KUnit registration in {marker['name']}")
        for pos in range(0, marker["size"], width):
            symbol = pointer(marker, dict(offset=pos, size=width), data=True)
            obj = objects[symbol]
            if obj["size"] != suite_size:
                raise ValueError(f"unexpected kunit_suite size for {symbol}")
            field = suite_fields["name"]
            off, n = field["offset"], field["size"]
            raw = stored(obj, "KUnit suite", [(off, n)])
            array = pointer(obj, suite_fields["test_cases"], data=True)
            row = {"section": marker["name"], "symbol": symbol,
                   "name": static_name(raw[off:off + n], "KUnit suite"),
                   "test_cases": array, "cases": cases(objects[array])}
            callbacks(row, obj, raw, suite_fields)
            suites.append(row)
    if imports:
        result["imports"] = sorted(imports)
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--library", required=True, type=Path, help="libneverd shared library")
    parser.add_argument("--kernel", type=Path, help="matching kernel image for split BTF")
    parser.add_argument("module", type=Path, help="Linux .ko file")
    args = parser.parse_args(argv)
    try:
        host = HostAPI(ctypes.CDLL(str(args.library.resolve(strict=True))))
        with Session.open(host=host) as session:
            session.set_debug_info(enabled=False)
            session.load(args.module)
            result = inventory(session, args.kernel)
    except (OSError, NeverDError, ValueError, KeyError) as error:
        print(error, file=sys.stderr)
        return 1
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
