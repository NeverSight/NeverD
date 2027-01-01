"""Read-only AMD update views for NeverD, inspired by Kaya Ercihan's Zenella.

Format and research ISA reference: https://github.com/amd-zenith/zenella
revision 687d821f7670761a7512ee3bbe2d5e51b849a8d5 (v2.2.0, GPL-3.0-only).
NeverD adapter using the bundled GPL-3.0-only Zenella decoder modules.
See NOTICE for sources and modifications. No Binary Ninja.
No firmware execution, authentication, decryption or update generation.
"""

from __future__ import annotations

from dataclasses import asdict
from functools import lru_cache
import importlib.util
import json
from pathlib import Path
import struct
import sys
from typing import Any

from neverd_plugin import (
    Architecture, ArchitectureImage, ArchitecturePlugin, FileRegion, Instruction, Operation,
    Plugin, PluginType, Register,
)
from neverd_plugin.architecture import Value, const, op, temp

# The host loads the entry point as an isolated file, not a package. Resolve
# its private decoder relative to this file, never via cwd or sys.path.
def _load_decoder() -> Any:
    path = Path(__file__).resolve().with_name("decoder") / "__init__.py"
    name = f"_neverd_zenella_{hash(path):x}"
    if name in sys.modules:
        return sys.modules[name]
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise ImportError(f"Cannot load Zenella decoder: {path}")
    package = importlib.util.module_from_spec(spec)
    sys.modules[name] = package
    try:
        spec.loader.exec_module(package)
    except BaseException:
        del sys.modules[name]
        raise
    return package


_decoder = _load_decoder()
legacy, reports, zen = _decoder.prezen_core, _decoder.reports, _decoder.zenella_core
ZEN5_UOP_FIELDS = _decoder.opcodes.ZEN5_UOP_FIELDS

# The state is a caller-owned byte bank, not the native NeverD x86 register file.
_REGS = tuple(Register(name, i * 8, 8) for i, name in enumerate(zen.REGISTERS))
_SEGMENTS = zen.SEGMENTS
_BASES = {key: Register(f"{name}_base", 256 + i * 8, 8)
          for i, (key, name) in enumerate(_SEGMENTS.items())}
_FLAGS = tuple(Register(f"{bank}_{name}", 304 + 4 * i + j, 1)
               for i, bank in enumerate(("uc", "native"))
               for j, name in enumerate(("zf", "cf", "sf", "of")))
# Keep the original named fields and offsets stable. Like Zenella, retain
# numbered segments even when their real-world purpose is unknown.
_NUMBERED = {n: Register(f"seg_{n}", 312 + 8 * i, 8)
             for i, n in enumerate(sorted(set(range(16)) - _BASES.keys()))}
_BANK = _REGS + tuple(_BASES.values()) + _FLAGS + tuple(_NUMBERED.values())
ZEN1 = Architecture("amd_zen1_ucode", _BANK, description="Zen 1 / Zen+ packages")
ZEN2 = Architecture("amd_zen2_ucode", _BANK, description="Zen 2 packages")
ZEN5 = Architecture("amd_zen5_ucode", description="Zen 5 inferred fields, not control flow",
                    configuration="layout=auto,base=0x1f00 | layout=manual,split=31:31")
PREZEN = Architecture("amd_prezen_ucode", description="K8 / K10 triads and control flow", graph_only=True)

_PACKAGE = 36
_FIRST = 0x380
_ROM = 0x1fc0
_SLOTS = 64
_HEADER = FileRegion("header", 0, 0x20, "AMD_MC_Header")
_MODERN = (
    _HEADER,
    FileRegion("signature", 0x20, 0x100, "opaque bytes"),
    FileRegion("modulus", 0x120, 0x100, "opaque bytes"),
    FileRegion("check", 0x220, 0x100, "opaque bytes"),
    FileRegion("options", 0x320, 4, "AMD_MC_UcodeOptions"),
    FileRegion("revision_copy", 0x324, 4, "u32le"),
)
_WIDTHS = zen.SIZE_CODE_TO_BYTES
_SUFFIX = {size: zen.SIZE_CODE_TO_SUFFIX[code] for code, size in _WIDTHS.items()}
_CONDITIONS = zen.BRANCH_NAMES
_ALU = {
    0x5f: ("add", "INT_ADD"), 0x5d: ("adc", "INT_ADD"),
    0x50: ("sub", "INT_SUB"), 0x52: ("sbb", "INT_SUB"),
    0x60: ("mul", "INT_MULT"), 0xb0: ("and", "INT_AND"),
    0xbe: ("or", "INT_OR"), 0xb5: ("xor", "INT_XOR"),
    0x40: ("shl", "INT_LEFT"), 0x48: ("shr", "INT_RIGHT"),
    0x4e: ("sar", "INT_ASHR"),
}


def _target(name: str, size: int, rom: int, condition: int = 1,
            flags: tuple[Register, ...] = ()) -> Instruction:
    text = f"{name} uc_{rom:04x}"
    if not _ROM <= rom < _ROM + _SLOTS:
        return Instruction(size, text, unsupported="target outside mapped packages")
    address = const(_FIRST + (rom - _ROM) * _PACKAGE)
    if condition == 1:
        return Instruction(size, text, (op("BRANCH", address),))
    ops, predicate = _predicate(condition, flags)
    ops.append(op("COND_BR", address, predicate))
    return Instruction(size, text, tuple(ops))


def _predicate(condition: int, flags: tuple[Register, ...]) -> tuple[list[Operation], Value]:
    zf, cf, sf, of = flags
    ops: list[Operation] = []
    if condition < 6:
        predicate: Value = cf if condition < 4 else zf
    elif condition < 8:
        predicate = temp(0, 1)
        ops.append(op("BOOL_OR", cf, zf, out=predicate))
    elif condition < 12:
        predicate = temp(0, 1)
        ops.append(op("BOOL_XOR", sf, of, out=predicate))
        if condition >= 10:
            ops.append(op("BOOL_OR", predicate, zf, out=temp(1, 1)))
            predicate = temp(1, 1)
    else:
        predicate = sf
    if condition & 1:
        ops.append(op("BOOL_NOT", predicate, out=temp(2, 1)))
        predicate = temp(2, 1)
    return ops, predicate


def _sequence(word: int, pc: int) -> Instruction:
    immediate = ".imm" if word & (1 << 20) else ""
    if word & (1 << 17):
        return _target("sw.branch" + immediate, 4, word & 0x1fff)
    if word & 1:
        return Instruction(4, "sw.continue", (op("BRANCH", const(pc + 4)),))
    if word & 2:
        return Instruction(4, "sw.complete" + immediate, (op("RETURN"),))
    return Instruction(4, f".seq {word:#010x}", unsupported="unknown sequence action")


def _memory(word: int, opcode: int, size: int, dest: Register, rs: Register,
            rt: Register, zf: Register) -> Instruction:
    mode = (word >> 45) & 3
    segment = (word >> 10) & 15
    base = _BASES.get(segment) or _NUMBERED[segment]
    if (mode, opcode) not in ((1, 0xde), (2, 0xa0)):
        return Instruction(8, f".u64 {word:#018x}", unsupported="unknown memory form")
    displacement = (word & 1023) * (8 if word & (1 << 19) else 1)
    address = temp(0, 8)
    terms = [rs.name]
    ops = [op("INT_ADD", base, rs, out=address)]
    if rt != _REGS[0]:
        terms.append(rt.name)
        ops.append(op("INT_ADD", address, rt, out=address))
    if displacement:
        terms.append(hex(displacement))
        ops.append(op("INT_ADD", address, const(displacement), out=address))
    segment_name = _SEGMENTS.get(segment, f"seg_{segment}")
    memory = f"{segment_name}:[{' + '.join(terms)}]"
    load = mode == 1
    text = (f"ld.{_SUFFIX[size]} {dest.name}, {memory}" if load
            else f"st.{_SUFFIX[size]} {memory}, {dest.name}")
    if word & (1 << 40) or (not load and word & (1 << 39)):
        return Instruction(8, text, unsupported="unknown memory flag effects")
    if load:
        ops.append(op("LOAD", address, out=dest))
        if word & (1 << 39):
            ops.append(op("INT_EQUAL", dest, const(0, size), out=zf))
    else:
        ops.append(op("STORE", address, dest))
    return Instruction(8, text, tuple(ops))


def _rotate(name: str, left: Register, count: Value, carry: Register | None) -> list[Operation]:
    """Rotate a width- or width+1-bit ring without undefined host shifts.

    In the carry ring, counts 0 and width are both legal. Select a zero
    contribution instead of evaluating a shift by width, also for qwords.
    """
    n = left.size
    width = n * 8
    through = name in ("rcl", "rcr")
    first, second = (("INT_LEFT", "INT_RIGHT") if name in ("rol", "rcl")
                     else ("INT_RIGHT", "INT_LEFT"))
    ring = const(width + int(through), n)
    k, back, amount = temp(8, n), temp(16, n), temp(24, n)
    result, part = temp(0, n), temp(32, n)
    ok = temp(40, 1)
    limit, mask, zero = const(width, n), const(width - 1, n), const(0, n)
    ops = [op("INT_REM" if through else "INT_AND", count, ring if through else mask, out=k),
           op("INT_SUB", ring, k, out=back)]
    for shift, distance, value in ((first, k, result), (second, back, part)):
        ops.extend((op("INT_AND", distance, mask, out=amount),
                    op(shift, left, amount, out=value),
                    op("INT_LESS", distance, limit, out=ok),
                    op("SELECT", ok, value, zero, out=value)))
    ops.append(op("INT_OR", result, part, out=result))
    if through and carry is not None:
        distance = k if first == "INT_LEFT" else back
        ops.extend((op("INT_SUB", distance, const(1, n), out=amount),
                    op("INT_AND", amount, mask, out=amount),
                    op("INT_ZEXT" if n > 1 else "COPY", carry, out=part),
                    op("INT_LEFT", part, amount, out=part),
                    op("INT_NOTEQUAL", k, zero, out=ok),
                    op("SELECT", ok, part, zero, out=part),
                    op("INT_OR", result, part, out=result)))
    return ops


def _shift(operation: str, left: Register, count: Value) -> list[Operation]:
    n = left.size
    bits = 8 * n
    result, amount = temp(0, n), temp(8, n)
    # A logical shift loses every input bit at width. An arithmetic shift
    # keeps the sign. Bound the actual host count before either operation.
    ok = temp(16, 1)
    ops = [op("INT_LESS", count, const(bits, n), out=ok),
           op("SELECT", ok, count, const(bits - 1, n), out=amount),
           op(operation, left, amount, out=result)]
    if operation != "INT_ASHR":
        ops.append(op("SELECT", ok, result, const(0, n), out=result))
    return ops


def _alu(word: int, opcode: int, size: int, dest: Register, left: Register,
         right: Value, spelling: str, flags: tuple[Register, ...]) -> Instruction:
    zf, cf, _, _ = flags
    write_z = bool(word & (1 << 39))
    write_c = bool(word & (1 << 40))
    read_c = bool(word & (1 << 38))
    if opcode in _ALU:
        name, operation = _ALU[opcode]
    elif 0x20 <= opcode <= 0x2f:
        name, operation = "sub2", "INT_SUB"
    elif opcode in zen.REGOP_NAMES:
        name, operation = zen.REGOP_NAMES[opcode], ""
    else:
        return Instruction(8, f".u64 {word:#018x}", unsupported=f"unknown opcode {opcode:#x}")
    modifiers = "".join(c for i, c in enumerate("zcZCn", 37) if word & (1 << i))
    operands = spelling if name == "mov" else f"{left.name}, {spelling}"
    text = f"{name}.{modifiers}{_SUFFIX[size]} {dest.name}, {operands}"
    if name == "nop":
        if write_c or write_z:
            return Instruction(8, text, unsupported="unknown nop flag effects")
        return Instruction(8, "nop", (op("NOP"),))
    logical = name in ("and", "or", "xor")
    if write_c and not logical and operation not in ("INT_ADD", "INT_SUB"):
        return Instruction(8, text, unsupported="unknown carry effect")

    # Capture the result and both carries before publishing a possibly aliased
    # destination. In particular adc r,r,k must test the *old* r and carry.
    result = temp(0, size)
    ops: list[Operation] = []
    if name in ("mov", "movxy_x", "movxy_y"):
        ops.append(op("COPY", left if name == "movxy_x" else right, out=result))
    elif name.startswith("movxy_"):
        # In Zenella's table MOVXY_NS uses opcode 0x9e, not 0x9d. Resolve
        # conditions by the named mnemonic, not by blindly masking the byte.
        condition = next(i for i, jump in _CONDITIONS.items() if jump == "j" + name[6:])
        ops, pred = _predicate(condition, flags)
        ops.append(op("SELECT", pred, right, left, out=result))
    elif name in ("rol", "ror", "rcl", "rcr"):
        ops = _rotate(name, left, right, cf if read_c else None)
    elif name in ("shl", "shr", "sar"):
        ops = _shift(operation, left, right)
    elif operation:
        ops.append(op(operation, left, right, out=result))
        if write_c and not logical:
            carry_op = "INT_CARRY" if operation == "INT_ADD" else "INT_LESS"
            ops.append(op(carry_op, left, right, out=temp(16, 1)))
        if name in ("adc", "sbb") and read_c:
            carry: Value = cf
            if size > 1:
                carry = temp(8, size)
                ops.append(op("INT_ZEXT", cf, out=carry))
            if write_c:
                ops.extend((op(carry_op, result, carry, out=temp(17, 1)),
                            op("BOOL_OR", temp(16, 1), temp(17, 1), out=temp(16, 1))))
            ops.append(op(operation, result, carry, out=result))
    else:
        return Instruction(8, text, unsupported="shift or rotate effects not modeled")
    if write_z:
        ops.append(op("INT_EQUAL", result, const(0, size), out=zf))
    if write_c:
        ops.append(op("COPY", const(0, 1) if logical else temp(16, 1), out=cf))
    ops.append(op("COPY", result, out=dest))
    return Instruction(8, text, tuple(ops))


def _zen_instruction(code: bytes, data: bytes, pc: int) -> Instruction:
    offset = pc - _FIRST
    lane = offset % _PACKAGE
    if lane == 32:
        return _sequence(int.from_bytes(data[:4], "little"), pc)
    if lane not in (0, 8, 16, 24):
        raise ValueError("not a micro-op boundary")
    word = int.from_bytes(data[:8], "little")
    opcode = (word >> 47) & 255
    if word & (1 << 36):
        return Instruction(8, f".u64 {word:#018x}", unsupported="unmodeled register modifier")
    flags = _FLAGS[4:] if word & (1 << 41) else _FLAGS[:4]
    memory = (word >> 45) & 3
    if not memory and opcode in _CONDITIONS:
        return _target(_CONDITIONS[opcode], 8, word & 0x1fff, opcode, flags)
    size = _WIDTHS.get((word >> 42) & 7)
    if size is None:
        return Instruction(8, f".u64 {word:#018x}", unsupported="unknown size code")
    rd, rs, rt = (_REGS[(word >> bit) & 31] for bit in (31, 26, 21))
    if memory:
        return _memory(word, opcode, size, rd.view(size), rs, rt, flags[0])
    rhs: Value = rt.view(size)
    spelling = rt.name
    if word & (1 << 19):
        value = word & 0xffff
        bits = 16
        if word & (1 << 17):
            # This is the preceding physical micro-op, never the previous
            # callback. A sequence word separates adjacent packages.
            previous = offset - (8 if lane else 12)
            if previous < 0:
                return Instruction(8, f".u64 {word:#018x}", unsupported="missing imm32 prefix")
            value |= int.from_bytes(code[previous:previous + 2], "little") << 16
            bits = 32
        if word & (1 << 16) and value >= 1 << (bits - 1):
            value -= 1 << bits
        spelling = hex(value)
        rhs = const(value % (1 << (size * 8)), size)
    return _alu(word, opcode, size, rd.view(size), rs.view(size), rhs, spelling, flags)


@lru_cache(maxsize=1)
def _processors() -> dict[str, list[str]]:
    db: dict[str, list[str]] = {}
    source = Path(zen.__file__).with_name("cpuid_descriptions.json")
    for row in json.loads(source.read_text(encoding="utf-8")):
        db.setdefault(row["cpuid"].strip().upper(), []).append(row["description"])
    return db


def _header(header: zen.PatchHeader) -> dict[str, Any]:
    family, model, stepping = header.effective_family_model
    descriptions = dict.fromkeys(name for cpuid in (header.expanded_cpuid, header.processor_signature)
                                 for name in _processors().get(f"{cpuid:08X}", ()))
    try:
        date = zen.header_date_iso(header)
    except ValueError:
        date = None
    return dict(header=asdict(header), date=hex(header.date), date_iso=date,
                revision=hex(header.revision), loader=hex(header.loader_id),
                processor_signature=hex(header.processor_signature),
                processor_revision=hex(header.processor_signature & 0xffff),
                part=hex(header.cpuid_part), expanded_cpuid=f"0x{header.expanded_cpuid:08x}",
                family=family, model=model, stepping=stepping, processors=list(descriptions),
                bios_revision=header.bios_revision, flags=hex(header.flags))


def _layout(regions: tuple[FileRegion, ...], meta: dict[str, Any]) -> str:
    lines = [f"{r.offset:#06x}..{r.offset + r.size:#06x}  {r.name}  {r.kind}" for r in regions]
    return "\n".join(lines) + "\n\n" + json.dumps(meta, ensure_ascii=False, indent=2)


def _zen12(data: bytes, arch: Architecture, meta: dict[str, Any]) -> ArchitectureImage:
    end = zen.ZEN12_PATCH_SIZE
    if len(data) < end:
        raise ValueError(f"truncated Zen 1/2 update: need {end:#x} bytes")
    entries = zen.decode_match_entries(data, zen.ZEN12_MATCH_OFFSET)
    matches = [{"rom": rom, "u": int(used)} for e in entries
               for rom, used in ((e.m1, e.u1), (e.m2, e.u2))]
    code = data[_FIRST:end]
    labels = {_FIRST + i * _PACKAGE: f"uc_{_ROM + i:04x}" for i in range(_SLOTS)}
    meta.update(match_words=[e.raw for e in entries], matches=matches, body_offset=_FIRST,
                packages=_SLOTS, package_bytes=_PACKAGE, update_bytes=end)
    regions = _MODERN + (FileRegion("matches", 0x328, _FIRST - 0x328, "AMD_Zen12_MatchEntry[22]"),
                         FileRegion("packages", _FIRST, len(code), "AMD_Zen12_InstructionPackage[64]"))

    directives = ("date", "revision", "format", "patchlen", "init", "checksum", "nbvid",
                  "nbdid", "sbvid", "sbdid", "cpuid", "biosrev", "flags")
    widths = (8, 8, 4, 2, 2, 8, 4, 4, 4, 4, 8, 2, 2)
    generation = "Zen1" if arch is ZEN1 else "Zen2"
    lines = [f"; Zenella {zen.CORE_VERSION} / ZenUtils-compatible {generation} disassembly",
             "", "; Header"]
    lines.extend(f".{key} 0x{value:0{width}x}" for key, width, value in
                 zip(directives, widths, meta["header"].values(), strict=True))
    lines.extend(["", "; Match Register"])
    lines.extend(f".match_reg {i} 0x{item['rom']:08x} ; enabled={item['u']}"
                 for i, item in enumerate(matches))
    lines.extend(["", "; Instruction Packages"])
    previous = 0
    for slot, words, sequence in zen.iter_package_words(code):
        raw = " ".join(f"0x{word:016x}" for word in words)
        lines.extend(["", f"; Slot {slot} @ 0x{_ROM + slot:04x} ({raw} 0x{sequence:08x})"])
        for word in words:
            lines.append(zen.decode_uop(word, previous).text())
            previous = word
        lines.append(zen.decode_sequence_word(sequence).text)
    return ArchitectureImage(
        arch, code, lambda window, pc: _zen_instruction(code, window, pc),
        base=_FIRST, file_offset=_FIRST, data_base=0, labels=labels, roots=tuple(labels),
        regions=regions, metadata=meta,
        reports={"layout": _layout(regions, meta), "listing": "\n".join(lines)},
    )


def _zen5(data: bytes, meta: dict[str, Any], configuration: str) -> ArchitectureImage:
    settings: dict[str, str] = {}
    for item in configuration.split(",") if configuration else ():
        key, _, value = item.strip().partition("=")
        if not value or key in settings or key not in {"layout", "split", "base", "diagnostics"}:
            raise ValueError(f"unknown or repeated Zen 5 option: {item}")
        settings[key] = value
    layout = settings.get("layout", "auto")
    if layout not in ("auto", "loader", "exact", "scan", "tail", "manual",
                      "sample-420", "zentool", "raw"):
        raise ValueError(f"unknown Zen 5 layout: {layout}")
    split = None
    if "split" in settings:
        match, mask = settings["split"].split(":")
        split = (int(match, 0), int(mask, 0))
        if min(split) < 0 or layout in ("tail", "scan", "raw", "zentool"):
            raise ValueError("invalid register split for this layout")
    patch_base: int | str = settings.get("base", "0x1f00")
    if isinstance(patch_base, str) and patch_base not in ("auto", "none"):
        patch_base = int(patch_base, 0)
        if not 0 <= patch_base <= 0x1fff:
            raise ValueError("expected a 13-bit patch base, auto or none")
    if settings.get("diagnostics", "on") not in ("on", "off"):
        raise ValueError("diagnostics must be on or off")

    # Only map this record, never appended data as part of the op-quad area.
    selector = int.from_bytes(data[8:10] if layout == "zentool" else data[0x322:0x324], "little")
    if selector not in zen.ZENTOOL_FORMATS:
        raise ValueError(f"unsupported Zen 5 layout {selector:#x}")
    size = zen.ZENTOOL_FORMATS[selector].patch_size
    if len(data) < size and layout != "raw":
        raise ValueError(f"truncated Zen 5 update: need {size:#x} bytes (use layout=raw for structure)")
    data = data[:size]
    if data[0x321]:
        layout = "raw"
    parsed = zen.parse_zen5_patch(data, layout=layout, register_split=split)
    geometry = parsed.geometry
    assert geometry is not None
    regions = tuple(FileRegion("padding" if r.name == "zero_padding" else r.name,
                               r.offset, len(r.raw), r.interpretation)
                    for r in parsed.regions if r.raw)
    meta.update(geometry=asdict(geometry), update_bytes=len(data), confidence=parsed.confidence,
                warnings=parsed.warnings, candidate_quads=len(parsed.quads),
                interpretation="experimental; no inferred control flow")
    for reg in parsed.regions:
        if reg.name in ("match_registers", "mask_registers", "register_words"):
            key = {"match_registers": "matches", "mask_registers": "masks"}.get(reg.name, reg.name)
            meta[key] = [value for value, in struct.iter_unpack("<I", reg.raw)]
    diagnostics = None
    if parsed.quads and len(data) == zen.ZEN5_PATCH_SIZE and settings.get("diagnostics") != "off":
        diagnostics = zen.zen5_alignment_diagnostics(data)
    views = {"structure": reports.render_patch_report(parsed, diagnostics)}
    scan = None
    instructions: dict[int, Instruction] = {}
    labels: dict[int, str] = {}
    if parsed.quads:
        base, end = geometry.quad_offset, geometry.code_end
        meta.update(body_offset=base, trailing_zero_bytes=next(
            (len(r.raw) for r in parsed.regions if r.name == "zero_padding"), 0))
        meta["body_sections"] = zen.zen5_detect_body_sections(parsed.quads, base)
        sequences = frozenset(q.sequence_word for q in parsed.quads)
        for index, quad in enumerate(parsed.quads):
            labels[quad.offset] = f"quad_{index:03d}"
            for n, tag in enumerate(quad.uops):
                prev = quad.uops[n - 1].word if n else None
                fields = " ".join(f"{name}={(tag.word >> bit) & ((1 << width) - 1):#x}"
                                  for name, bit, width in ZEN5_UOP_FIELDS)
                text = zen.zen5_uop_field_text(tag, prev_word=prev, sequence_words=sequences)
                instructions[tag.offset] = Instruction(8, f"{text} ; {fields}",
                                                       unsupported="inferred fields only")
            seq = zen.decode_zentool_sequence_word(quad.sequence_word)
            instructions[quad.offset + 32] = Instruction(
                4, f".seq {quad.sequence_word:#010x} ; {seq.text}",
                unsupported="sequence projection, not a proven edge")
        for section in meta["body_sections"]:
            labels[section["offset"]] = "amd_mc_" + section["name"]
        views["flow"] = "\n".join(zen.render_zen5_flow_sequence(parsed, patch_base))
        views["flow-detail"] = "\n".join(zen.render_zen5_flow_listing(parsed, patch_base))
        if len(data) == zen.ZEN5_PATCH_SIZE:
            scan = zen.zen5_scan_body_offsets(data)
            views["scan-boundary"] = reports.render_boundary_scan(scan)
    else:
        base, end = 0, len(data)
    views["layout"] = _layout(regions, meta)

    def report_data(view: str) -> dict[str, Any]:
        result = reports.parsed_to_dict(parsed, diagnostics)
        if view == "scan-boundary":
            result["boundary_scan"] = scan
        elif view in ("flow", "flow-detail"):
            address, _ = zen.zen5_resolve_patch_base(parsed.quads, patch_base)
            result["flow_patch_base"] = address
            result["flow_chains"] = zen.zen5_flow_to_dict(zen.zen5_flow_chains(parsed, address))
        return result

    def decode(window: bytes, pc: int) -> Instruction:
        if not instructions:
            raise ValueError("raw structure only; no decoded op-quads")
        if pc not in instructions:
            raise ValueError("not an op-quad boundary")
        return instructions[pc]

    return ArchitectureImage(ZEN5, data[base:end], decode, base=base, file_offset=base,
                             labels=labels, regions=regions, metadata=meta, data_base=0 if parsed.quads else None,
                             reports=views, report_data=report_data)


def _legacy(data: bytes) -> ArchitectureImage:
    detection = legacy.detect_prezen(data)
    if not detection.matched:
        raise ValueError(detection.reason)
    parsed = legacy.parse_prezen_patch(data)
    if not parsed.complete:
        raise ValueError("truncated K8/K10 triad table")
    header = parsed.header
    first = legacy.PREZEN_PATCH_RAM_BYTE_OFFSET
    size = legacy.PREZEN_TRIAD_SIZE
    labels = {first + triad.index * size: triad.label for triad in parsed.triads}
    handlers = {f"uc_{reg.handler_triad:04x}": reg.rom_address for reg in parsed.match_registers
                if reg.used and legacy.prezen_triad_byte_offset(reg.handler_triad) in labels}
    roots = {first, *(pc for pc, label in labels.items() if label in handlers)}
    transfers: dict[int, tuple[int, ...]] = {}
    rows: dict[int, Instruction] = {}
    for triad in parsed.triads:
        start = first + triad.index * size
        for lane, insn in enumerate(triad.ops):
            pc = start + lane * 8
            text = insn.text()
            if insn.is_jcc:
                target = insn.branch_byte_offset
                if target in labels:
                    roots.add(target)
                    transfers[pc] = (target, pc + 8)
                    text = f"jcc {insn.cc_name}, {labels[target]}"
                else:
                    transfers[pc] = (pc + 8,)
                    text += " ; external ROM"
            reason = "control flow only" if insn.known else f"unknown opcode {insn.operation:#x}"
            rows[pc] = Instruction(8, text, unsupported=reason)
        sequence = triad.sequence
        target = sequence.target_byte_offset
        pc = start + 24
        text = sequence.text.replace("sw_", "sw.")
        if sequence.action != "next":
            if pc + 4 in labels:
                roots.add(pc + 4)
            if target is not None and target in labels:
                roots.add(target)
                transfers[pc] = (target,)
                text = f"sw.branch {labels[target]}"
            else:
                transfers[pc] = ()
                if target is not None:
                    text += " ; external ROM"
        rows[pc] = Instruction(4, text, unsupported="control flow only")

    def decode(window: bytes, pc: int) -> Instruction:
        if pc not in rows:
            raise ValueError("not a triad instruction boundary")
        return rows[pc]

    regions = (FileRegion("header", 0, 0x20, "AMD_PreZen_Header"),
               FileRegion("matches", 0x20, 0x20, "AMD_PreZen_MatchRegister[8]"),
               FileRegion("triads", 0x40, parsed.mapped_size, "AMD_PreZen_TriadObfuscated[]"))
    meta = dict(body_offset=0x40, match_words=[m.raw for m in parsed.match_registers],
                handlers=handlers, triads=parsed.triad_count, update_bytes=header.expected_size,
                header={k: v.hex() if isinstance(v, bytes) else v for k, v in asdict(header).items()},
                listing_bytes="decoded", stored_bytes=data[0x40:header.expected_size].hex(),
                family=header.family, microarch=header.microarch, date_iso=header.date_iso,
                cpuid=header.cpuid, loader=hex(header.loader_id), revision=hex(header.patch_level),
                family_model_stepping=header.cpuid_family_model_stepping,
                checksum_ok=parsed.checksum_ok, warnings=parsed.warnings,
                decoded_sha256=parsed.decoded_sha256)
    return ArchitectureImage(PREZEN, parsed.decoded_bytes, decode, base=first, data_base=0,
                             labels=labels, roots=tuple(sorted(roots)), transfers=transfers,
                             regions=regions, metadata=meta,
                             reports={"layout": _layout(regions, meta),
                                      "listing": "\n".join(legacy.render_prezen_listing(parsed))})


@Plugin(name="Zenella", version="2.2.0", author="NeverD contributors",
        description="Zenella: AMD update layouts, triads, packages and Zen 5 reports",
        type=PluginType.PROCESSOR)
class Zenella(ArchitecturePlugin):
    architectures = (ZEN1, ZEN2, ZEN5, PREZEN)

    def probe(self, data: bytes) -> str | None:
        try:
            return self.load(data, None).architecture.name
        except ValueError:
            return None

    def load(self, data: bytes, architecture: str | None) -> ArchitectureImage:
        return self._open(data, architecture, "")

    def load_configured(self, data: bytes, architecture: str, configuration: str) -> ArchitectureImage:
        return self._open(data, architecture, configuration)

    def _open(self, data: bytes, architecture: str | None, configuration: str) -> ArchitectureImage:
        if len(data) < 0x20:
            raise ValueError("truncated AMD update header")
        header = zen.parse_patch_header(data)
        if header.loader_id in legacy.PREZEN_LOADER_IDS:
            if architecture not in (None, PREZEN.name):
                raise ValueError("legacy loader conflicts with selected architecture")
            return _legacy(data)
        if len(data) < 0x328:
            raise ValueError("truncated AMD update options")
        detection = zen.detect_profile(data)
        detected = {zen.ZEN1: ZEN1, zen.ZEN2: ZEN2, zen.ZEN5: ZEN5}.get(detection.profile)
        selected = next((a for a in self.architectures if a.name == architecture), detected)
        if selected is None:
            raise ValueError("unknown processor revision; select --arch explicitly")
        if selected == PREZEN or (detected is not None and selected != detected):
            raise ValueError("selected architecture conflicts with update header")
        options = zen.parse_patch_options(data)
        meta = _header(header)
        meta.update(autorun=options.autorun, encrypted=options.encrypted, layout=hex(options.loaderid),
                    revision_copy=hex(int.from_bytes(data[0x324:0x328], "little")),
                    selection="explicit" if architecture else "processor revision",
                    identification=detection.reason)
        if selected == ZEN5:
            return _zen5(data, meta, configuration)
        if options.encrypted:
            raise ValueError("encrypted body: no instruction interpretation available")
        if header.loader_id != 0x8004 or options.loaderid not in (0, 0x8004):
            raise ValueError("expected a Zen 1/2 0x8004 update layout")
        return _zen12(data, selected, meta)
