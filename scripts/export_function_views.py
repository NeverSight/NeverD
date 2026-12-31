#!/usr/bin/env python3
"""Read a sealed, anonymous inputs stage. Never open a source or truth directory."""

from __future__ import annotations

import argparse
from contextlib import ExitStack
import ctypes
import os
from pathlib import Path
import re
import sys

if __package__:
    from . import function_corpus as fc
else:
    import function_corpus as fc

SDK = Path(__file__).resolve().parents[1] / "pluginsdk" / "python"
sys.path.insert(0, str(SDK))
from neverd_plugin import NeverDError, Session, __version__
from neverd_plugin._limits import MAX_CODE_VIEW_PAGE_LINES
from neverd_plugin.ffi import HostAPI


# NEVERD_DISASM_FLOW: use recovered SDK targets, not mnemonic guesses.
FLOW = 1
STAGES = {"low": "low", "med": "med", "high": "high",
          "highc": "c", "llvmc": "llvmc", "fast": "fast"}


def validate_instance(row):
    fc.require(isinstance(row, dict) and set(row) == {
        "instance_id", "entry", "arch", "binary_sha256"
    }, "expected anonymous instance fields only")
    for key in ("instance_id", "binary_sha256"):
        fc.require(isinstance(row[key], str) and re.fullmatch("[a-f0-9]{64}", row[key]),
                   f"invalid {key}")
    fc.require(type(row["entry"]) is int and 0 <= row["entry"] < 2**64, "invalid entry")
    fc.require(row["arch"] in ("x86_64", "aarch64"), "unsupported architecture")


def address(value):
    fc.require(isinstance(value, str) and re.fullmatch("0x[0-9a-fA-F]{1,16}", value),
               "invalid SDK address")
    return int(value, 16)


def recovered(image, entry, limit, status):
    """Walk recovered starts, including reached blocks below the entry."""
    rows = []
    cursor, last = 0, -1
    status.update(options=FLOW, pages=0, complete=None, lift_complete=None,
                  unresolved_control=None)
    while True:
        page = image.function_disasm(entry, cursor, limit, options=FLOW)
        status["pages"] += 1
        fc.require(isinstance(page, dict) and "next_address" in page and
                   type(page.get("lift_complete")) is bool, "missing instruction metadata")
        lift = page["lift_complete"]
        chunk = page.get("instructions")
        fc.require(isinstance(chunk, list) and 0 < len(chunk) <= limit, "empty or invalid page")
        if rows:
            fc.require(lift == status["lift_complete"], "inconsistent lift status")
            fc.require(address(chunk[0]["addr"]) == cursor, "inconsistent instruction cursor")
        status["lift_complete"] = lift
        for row in chunk:
            pc = address(row["addr"])
            fc.require(pc > last and isinstance(row["mnemonic"], str) and row["mnemonic"] and
                       isinstance(row["op_str"], str) and type(row["size"]) is int and
                       row["size"] > 0 and len(bytes.fromhex(row["bytes"])) == row["size"],
                       "invalid or out-of-order native instruction")
            last = pc
            rows.append(row)
        if page["next_address"] is None:
            break
        cursor = address(page["next_address"])
        fc.require(cursor > last, "stalled instruction cursor")
    status["complete"] = True
    fc.require(any(address(row["addr"]) == entry for row in rows), "missing function entry")
    # Observed transfers without direct targets; an empty list is not proof of closure.
    status["unresolved_control"] = [
        row["addr"] for row in rows
        if row.get("flow") in ("ijump", "icall", "call", "jump", "cjump")
        and row.get("target") is None
    ]
    if not lift or any(row.get("flow") == "unlifted" for row in rows):
        status["reason"] = "incomplete_lift"
    elif status["unresolved_control"]:
        status["reason"] = "unresolved_control"
    return rows


def rendered(image, entry, stage, limit, status):
    """Preserve native text verbatim. Check page continuity before concatenating."""
    status.update(representation=stage, pages=0, complete=None)
    offset = byte_offset = 0
    parts, anchors = [], []
    while True:
        page = image.ir_view(entry, stage, offset, limit)
        status["pages"] += 1
        fc.require(isinstance(page, dict) and page.get("schema_version") == 1 and
                   page.get("representation") == stage and address(page["address"]) == entry,
                   "wrong view identity")
        mapping = page.get("mapping_status")
        if mapping not in ("instruction_anchors", "library_regions"):
            fc.require(offset == 0, "changed mapping status")
            status.update(reason=mapping or "unknown_mapping", mapping_status=mapping)
            return None
        total, rows, text = page["total_lines"], page["rows"], page["text"]
        fc.require(type(page["offset"]) is int and page["offset"] == offset and
                   type(total) is int and type(page["complete"]) is bool and
                   isinstance(rows, list) and 0 < len(rows) <= limit and
                   isinstance(text, str) and text and
                   text.count("\n") + (not text.endswith("\n")) == len(rows),
                   "invalid view page")
        if stage in ("c", "llvmc"):
            fc.require(page["byte_offset"] == byte_offset, "inconsistent source byte offset")
        fc.require(("partial" not in page or type(page["partial"]) is bool) and
                   ("left_out" not in page or isinstance(page["left_out"], str)),
                   "invalid partial or omission flag")
        # v1 emits partial and left_out markers only when applicable.
        # Keep missing markers as null; strict lifting is checked separately.
        metadata = {key: page.get(key) for key in (
            "mapping_status", "provenance_complete", "total_lines", "partial",
            "left_out", "dialect", "call_snapshot", "variable_snapshot", "prelude")}
        if offset:
            fc.require(metadata == initial, "inconsistent view metadata")
        else:
            initial = metadata
            status.update(metadata)
        end = offset + len(rows)
        for line, row in enumerate(rows, offset):
            fc.require(row["line"] == line and isinstance(row["addresses"], list),
                       "inconsistent view row")
        fc.require(end <= total and page["complete"] == (end == total) and
                   (page["next_offset"] is None if end == total else
                    type(page["next_offset"]) is int and page["next_offset"] == end),
                   "inconsistent view cursor or completion")
        anchors.extend(rows)
        parts.append(text)
        offset, byte_offset = end, byte_offset + len(text.encode())
        if page["complete"]:
            break
    status["complete"] = True
    if status["partial"] or status["left_out"] is not None:
        status["reason"] = "partial" if status["partial"] else "left_out"
        return None
    status["anchors"] = anchors
    return "".join(parts)


def units(image, instance, instructions, disasm, status):
    entry = instance["entry"]
    result = []
    status["analysis_only"] = None
    for row in instructions:
        pc = address(row["addr"])
        unit = image.instruction_ir(entry, pc)
        fc.require(unit["schema_version"] == 1 and address(unit["function"]) == entry and
                   address(unit["address"]) == pc and unit["architecture"] == instance["arch"] and
                   unit["lift_complete"] is disasm["lift_complete"] and
                   type(unit.get("analysis_only")) is bool and
                   isinstance(unit["occurrences"], list) and unit["occurrences"],
                   "missing or inconsistent instruction IR")
        if result:
            fc.require(status["analysis_only"] == unit["analysis_only"],
                       "inconsistent analysis status")
        status["analysis_only"] = unit["analysis_only"]
        for occ in unit["occurrences"]:
            fc.require(address(occ["addr"]) == pc and occ["bytes"] == row["bytes"] and
                       isinstance(occ["operations"], list), "inconsistent instruction occurrence")
        result.append(unit)
    if status["analysis_only"]:
        status["reason"] = "analysis_only"
    return result


def graph(image, entry, status):
    cfg = image.cfg(entry)
    fc.require(not image.last_error and cfg and address(cfg["entry"]) == entry and
               isinstance(cfg["nodes"], list) and cfg["nodes"] and
               isinstance(cfg["edges"], list), "missing or inconsistent CFG")
    status["analysis_only"] = cfg.get("analysis_only")
    if status["analysis_only"] is True:
        status["reason"] = "analysis_only"
    return cfg


def xrefs(image, entry, instructions):
    # xrefs_from is keyed by the *instruction*, not by its parent function.
    incoming = image.xrefs_to(entry)
    fc.require(not image.last_error and isinstance(incoming, list), "incoming xrefs unavailable")
    outgoing = {}
    for row in instructions:
        refs = image.xrefs_from(address(row["addr"]))
        fc.require(not image.last_error and isinstance(refs, list), "outgoing xrefs unavailable")
        if refs:
            outgoing[row["addr"]] = refs
    return {"to_entry": incoming, "from_instructions": outgoing}


def collect(image, instance, page_size, *, fast_image):
    entry = instance["entry"]
    status = {}
    result = dict(instance_id=instance["instance_id"], status=status, asm=None, asm_ir=None)

    def record(name, operation):
        details = status[name] = {"reason": None}
        try:
            result[name] = operation(details)
        except NeverDError as error:
            result[name] = None
            details.update(reason="sdk_error", diagnostic=str(error))
        except (KeyError, TypeError, ValueError) as error:
            result[name] = None
            details.update(reason="invalid_view", diagnostic=str(error))

    record("instructions", lambda s: recovered(image, entry, page_size, s))
    instructions = result["instructions"]
    if instructions:
        record("instruction_ir", lambda s: units(image, instance, instructions,
                                                status["instructions"], s))
    else:
        result["instruction_ir"] = None
        status["instruction_ir"] = {"reason": "no_instructions"}
    record("cfg", lambda s: graph(image, entry, s))
    failure = next((status[key]["reason"] for key in ("instructions", "instruction_ir", "cfg")
                    if status[key]["reason"]), None)
    for name, stage in STAGES.items():
        if name == "fast":
            continue
        record(name, lambda s: rendered(image, entry, stage, page_size, s))
        if name in ("highc", "llvmc") and failure and result[name] is not None:
            result[name] = None
            status[name]["reason"] = failure
    # The xref API may prepare a whole-image pipeline. Run it after all
    # function-local observations, never in the middle of a paged snapshot.
    if instructions:
        record("xrefs", lambda _: xrefs(image, entry, instructions))
    else:
        result["xrefs"] = None
        status["xrefs"] = {"reason": "no_instructions"}
    # Fast reads the image list, not temporary entries from normal analysis.
    # Give it a cold disposable session and only the supplied start when
    # unlisted. Never save that edit or feed it back into normal analysis.
    def fast(details):
        function = fast_image.function_at(entry)
        listed = function is not None and function.address == entry
        details["entry_source"] = "listed" if listed else "supplied"
        if not listed and fast_image.raw.session_call("neverd_func_create", entry) != 0:
            raise NeverDError(fast_image.last_error or "could not set the known Fast entry")
        return rendered(fast_image, entry, "fast", page_size, details)

    record("fast", fast)
    status["asm"] = {"reason": failure}
    status["asm_ir"] = {"reason": failure or status["med"]["reason"]}
    if not failure:
        listing = "\n".join(
            f'{row["addr"]}: {row["mnemonic"]} {row["op_str"]}'.rstrip()
            for row in instructions)
        result["asm"] = f'{instance["arch"]} entry={entry:#x}\n{listing}\n'
        if result["med"] is not None:
            result["asm_ir"] = result["asm"] + "\n" + result["med"]
    return result


def export(inputs: Path, library: Path, output: Path, page_size: int):
    fc.require(0 < page_size <= MAX_CODE_VIEW_PAGE_LINES,
               f"page size must be in [1, {MAX_CODE_VIEW_PAGE_LINES}]")
    fc.require(not output.resolve().is_relative_to(inputs.resolve()), "output inside inputs")
    receipt = fc.verify_stage(inputs, "inputs")
    instances = fc.read_rows(inputs / "instances.jsonl")
    fc.require(instances, "empty inputs")
    ids = set()
    files = {"instances.jsonl"}
    for row in instances:
        validate_instance(row)
        fc.require(row["instance_id"] not in ids, "duplicate instance")
        ids.add(row["instance_id"])
        binary = row["binary_sha256"] + ".elf"
        fc.require(receipt["files"].get(binary) == row["binary_sha256"], "wrong binary digest")
        files.add(binary)
    fc.require(files == set(receipt["files"]), "unexpected files in inputs")
    library = library.resolve(strict=True)
    with ExitStack() as stack:
        if hasattr(os, "add_dll_directory"):
            stack.enter_context(os.add_dll_directory(str(library.parent)))
        host = HostAPI(ctypes.CDLL(str(library)))
        engine = host.owned_string("neverd_version_number")
        fc.require(engine == __version__, "SDK and engine version mismatch")

        def records():
            for row in instances:
                with Session.open(host=host) as image, Session.open(host=host) as fast_image:
                    for session in (image, fast_image):
                        session.set_debug_info(enabled=False)
                        session.load(inputs / (row["binary_sha256"] + ".elf"))
                    fc.require(image.format == "ELF" and image.architecture == row["arch"],
                               "unexpected image format or architecture")
                    yield collect(image, row, page_size, fast_image=fast_image)

        output.mkdir(parents=True, exist_ok=False)
        fc.write_rows(output / "views.jsonl", records())
    fc.seal(output, "views", inputs_sha256=fc.digest(inputs / "manifest.json"),
            engine_sha256=fc.digest(library), engine_version=engine,
            sdk_version=__version__, sdk_sha256=fc.digest(SDK / "neverd_plugin" / "api.py"),
            exporter_sha256=fc.digest(Path(__file__)), page_size=page_size,
            debug_info=False, selected_ir="med", representations=STAGES)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inputs", type=Path, required=True)
    parser.add_argument("--library", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--page-size", type=int, default=128)
    args = parser.parse_args()
    try:
        export(args.inputs, args.library, args.output_dir, args.page_size)
    except (OSError, ValueError, NeverDError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
