"""Read-only AMD update views for NeverD, inspired by Kaya Ercihan's Zenella.

Format and research ISA reference: https://github.com/amd-zenith/zenella
revision 687d821f7670761a7512ee3bbe2d5e51b849a8d5 (v2.2.0, GPL-3.0-only).
Independent NeverD implementation; no Binary Ninja or Zenella imports.
No firmware execution, authentication, decryption or update generation.
"""

from __future__ import annotations

import struct

from neverd_plugin import (
    Architecture, ArchitectureImage, ArchitecturePlugin, FileRegion, Instruction, Operation,
    Plugin, PluginType, Register,
)
from neverd_plugin.architecture import Value, const, op, temp

# The state is a caller-owned byte bank, not the native NeverD x86 register file.
_NAMES = [f"reg{i}" for i in range(16)] + "rax rcx rdx rbx rsp rbp rsi rdi".split()
_NAMES += [f"r{i}" for i in range(8, 16)]
_REGS = tuple(Register(name, i * 8, 8) for i, name in enumerate(_NAMES))
_SEGMENTS = {0: "vs", 1: "cpuid", 5: "msr1", 6: "ls", 9: "ucode", 12: "msr2"}
_BASES = {key: Register(f"{name}_base", 256 + i * 8, 8)
          for i, (key, name) in enumerate(_SEGMENTS.items())}
_FLAGS = tuple(Register(f"{bank}_{name}", 304 + 4 * i + j, 1)
               for i, bank in enumerate(("uc", "native"))
               for j, name in enumerate(("zf", "cf", "sf", "of")))
_BANK = _REGS + tuple(_BASES.values()) + _FLAGS
ZEN1 = Architecture("amd_zen1_ucode", _BANK, description="Zen 1 / Zen+ packages")
ZEN2 = Architecture("amd_zen2_ucode", _BANK, description="Zen 2 packages")
ZEN5 = Architecture("amd_zen5_ucode", description="Zen 5 inferred fields, not control flow")
PREZEN = Architecture("amd_prezen_ucode", description="K8 / K10 triad listing")

_PACKAGE = 36
_FIRST = 0x380
_ROM = 0x1fc0
_SLOTS = 64
_HEADER = FileRegion("header", 0, 0x20, "AMD update header")
_MODERN = (
    _HEADER,
    FileRegion("signature", 0x20, 0x100, "opaque bytes"),
    FileRegion("modulus", 0x120, 0x100, "opaque bytes"),
    FileRegion("check", 0x220, 0x100, "opaque bytes"),
    FileRegion("options", 0x320, 4, "u8, u8, u16le"),
    FileRegion("revision_copy", 0x324, 4, "u32le"),
)
_WIDTHS = {0: 1, 1: 2, 3: 4, 7: 8}
_SUFFIX = {1: "b", 2: "w", 4: "d", 8: "q"}
_CONDITIONS = ("", "jmp", "jb", "jnb", "jz", "jnz", "jbe", "ja",
               "jl", "jge", "jle", "jg", "js", "jns")
_ALU = {
    0x5f: ("add", "INT_ADD"), 0x5d: ("adc", "INT_ADD"),
    0x50: ("sub", "INT_SUB"), 0x52: ("sbb", "INT_SUB"),
    0x60: ("mul", "INT_MULT"), 0xb0: ("and", "INT_AND"),
    0xbe: ("or", "INT_OR"), 0xb5: ("xor", "INT_XOR"),
    0x40: ("shl", "INT_LEFT"), 0x48: ("shr", "INT_RIGHT"),
    0x4e: ("sar", "INT_ASHR"),
}
_OTHER = {0xff: "nop", 0xa0: "mov", 0x90: "movxy_x", 0x91: "movxy_y",
          0x41: "scl", 0x49: "scr",
          0x42: "rol", 0x4a: "ror", 0x44: "rcl", 0x4c: "rcr"}


def _target(name: str, size: int, rom: int, condition: int = 1,
            flags: tuple[Register, ...] = ()) -> Instruction:
    text = f"{name} uc_{rom:04x}"
    if not _ROM <= rom < _ROM + _SLOTS:
        return Instruction(size, text, unsupported="target outside mapped packages")
    address = const(_FIRST + (rom - _ROM) * _PACKAGE)
    if condition == 1:
        return Instruction(size, text, (op("BRANCH", address),))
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
    ops.append(op("COND_BR", address, predicate))
    return Instruction(size, text, tuple(ops))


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
    base = _BASES.get(segment)
    if base is None or (mode, opcode) not in ((1, 0xde), (2, 0xa0)):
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
    memory = f"{_SEGMENTS[segment]}:[{' + '.join(terms)}]"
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


def _rotate(name: str, left: Register, count: int, carry: Register | None) -> list[Operation]:
    """An immediate rotation strictly below the width; never shift by the width."""
    size = left.size
    bits = size * 8
    result, part = temp(0, size), temp(8, size)
    if not count:
        return [op("COPY", left, out=result)]
    towards_left = name in ("rol", "rcl")
    first, second = ("INT_LEFT", "INT_RIGHT") if towards_left else ("INT_RIGHT", "INT_LEFT")
    ops = [op(first, left, const(count, size), out=result)]
    through_carry = name in ("rcl", "rcr")
    wrapped = bits - count + int(through_carry)
    if wrapped < bits:
        ops.extend((op(second, left, const(wrapped, size), out=part),
                    op("INT_OR", result, part, out=result)))
    if through_carry and carry is not None:
        position = count - 1 if towards_left else bits - count
        ops.extend((op("INT_ZEXT" if size > 1 else "COPY", carry, out=part),
                    op("INT_LEFT", part, const(position, size), out=part),
                    op("INT_OR", result, part, out=result)))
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
    elif opcode in _OTHER:
        name, operation = _OTHER[opcode], ""
    elif 0x90 <= opcode <= 0x9f:
        return Instruction(8, f"movxy.{opcode & 15:x} {dest.name}, {left.name}, {spelling}",
                           unsupported="conditional selection not established")
    else:
        return Instruction(8, f".u64 {word:#018x}", unsupported=f"unknown opcode {opcode:#x}")
    modifiers = "".join(c for i, c in enumerate("zcZCn", 37) if word & (1 << i))
    operands = spelling if name == "mov" else f"{left.name}, {spelling}"
    text = f"{name}.{modifiers}{_SUFFIX[size]} {dest.name}, {operands}"
    if name == "nop":
        if write_c or write_z:
            return Instruction(8, text, unsupported="unknown nop flag effects")
        return Instruction(8, "nop", (op("NOP"),))
    if write_c and operation not in ("INT_ADD", "INT_SUB"):
        return Instruction(8, text, unsupported="unknown carry effect")

    # Capture the result and both carries before publishing a possibly aliased
    # destination. In particular adc r,r,k must test the *old* r and carry.
    result = temp(0, size)
    ops: list[Operation] = []
    if name in ("mov", "movxy_x", "movxy_y"):
        ops.append(op("COPY", left if name == "movxy_x" else right, out=result))
    elif name in ("rol", "ror", "rcl", "rcr"):
        if isinstance(right, Register) or right.value >= 8 * size:
            return Instruction(8, text, unsupported="unproved rotate count")
        ops = _rotate(name, left, right.value, cf if read_c else None)
    elif operation:
        if name in ("shl", "shr", "sar") and (
                isinstance(right, Register) or right.value >= 8 * size):
            return Instruction(8, text, unsupported="unproved shift count")
        ops.append(op(operation, left, right, out=result))
        if write_c:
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
        ops.append(op("COPY", temp(16, 1), out=cf))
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
    if not memory and 0 < opcode < len(_CONDITIONS):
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


def _zen12(data: bytes, arch: Architecture, header: dict[str, object]) -> ArchitectureImage:
    end = _FIRST + _SLOTS * _PACKAGE
    if len(data) < end:
        raise ValueError(f"truncated Zen 1/2 update: need {end:#x} bytes")
    words = struct.unpack_from("<22I", data, 0x328)
    matches = [{"rom": (word >> shift) & 0x1fff, "u": (word >> (shift + 13)) & 1}
               for word in words for shift in (0, 14)]
    code = data[_FIRST:end]
    labels = {_FIRST + i * _PACKAGE: f"uc_{_ROM + i:04x}" for i in range(_SLOTS)}
    return ArchitectureImage(
        arch, code, lambda window, pc: _zen_instruction(code, window, pc),
        base=_FIRST, file_offset=_FIRST, labels=labels,
        regions=_MODERN + (FileRegion("matches", 0x328, _FIRST - 0x328, "u32le[22]"),
                           FileRegion("packages", _FIRST, len(code), "Zen package[64]")),
        metadata=dict(header, match_words=words, matches=matches, body_offset=_FIRST,
                      packages=_SLOTS, package_bytes=_PACKAGE, update_bytes=end),
    )


def _zen5_instruction(data: bytes, pc: int, base: int) -> Instruction:
    lane = (pc - base) % _PACKAGE
    if lane == 32:
        text = f".seq {int.from_bytes(data[:4], 'little'):#010x}"
        return Instruction(4, text, unsupported="sequence word, not a proven edge")
    if lane not in (0, 8, 16, 24):
        raise ValueError("not an op-quad boundary")
    word = int.from_bytes(data[:8], "little")
    fields = (("opcode", 47, 8), ("rd", 31, 5), ("rs", 26, 5), ("rt", 21, 5),
              ("imm16", 0, 16), ("imm_flags", 16, 5), ("flags", 36, 6),
              ("size", 42, 3), ("ld", 45, 1), ("st", 46, 1), ("mid", 55, 4),
              ("class", 59, 3), ("hi", 62, 2))
    text = " ".join(f"{name}={(word >> bit) & ((1 << width) - 1):#x}"
                    for name, bit, width in fields)
    return Instruction(8, text, unsupported="inferred fields only")


def _zen5(data: bytes, selector: int, header: dict[str, object]) -> ArchitectureImage:
    # The 0x8010 serialized view does not establish a match/mask split.
    tables: tuple[FileRegion, ...]
    if selector == 0x8015:
        base = 0x420
        tables = (FileRegion("matches", 0x328, 0x7c, "u32le[31]"),
                  FileRegion("masks", 0x3a4, 0x7c, "u32le[31]"))
        header["matches"] = struct.unpack_from("<31I", data, 0x328)
        header["masks"] = struct.unpack_from("<31I", data, 0x3a4)
    elif selector == 0x8010:
        base = 0x418
        tables = (FileRegion("register_words", 0x328, 0xf0, "u32le[60]"),)
        header["register_words"] = struct.unpack_from("<60I", data, 0x328)
    else:
        raise ValueError(f"unsupported Zen 5 layout {selector:#x}")
    # Keep the whole last nonzero record, including a zero sequence word.
    length = len(data[base:].rstrip(b"\0"))
    count = (length + _PACKAGE - 1) // _PACKAGE
    end = base + count * _PACKAGE
    if not count or end > len(data):
        raise ValueError("empty or incomplete Zen 5 op-quad region")
    regions = _MODERN + tables + (
        FileRegion("body", base, end - base, f"candidate op-quad[{count}]"),)
    if end < len(data):
        regions += (FileRegion("padding", end, len(data) - end, "zero bytes"),)
    return ArchitectureImage(
        ZEN5, data[base:end], lambda window, pc: _zen5_instruction(window, pc, base),
        base=base, file_offset=base, regions=regions,
        labels={base + i * _PACKAGE: f"quad_{i:03d}" for i in range(count)},
        metadata=dict(header, body_offset=base, candidate_quads=count,
                      trailing_zero_bytes=len(data) - end, update_bytes=len(data),
                      interpretation="experimental; no inferred control flow"),
    )


_TRIAD = 28
_LEGACY_BASE = 0xc00 * _TRIAD
_LEGACY_OPS = {
    0: "add", 1: "or", 2: "adc", 3: "sbb", 4: "and", 5: "sub", 6: "xor",
    7: "cmp", 8: "test", 0x10: "rll", 0x11: "rrl", 0x14: "sll", 0x15: "srl",
    0x40: "writepc", 0x60: "mov", 0x70: "mul", 0x71: "imul", 0x72: "muleh",
    0x73: "mulel", 0x7a: "div1", 0x7c: "div2", 0x7f: "ld", 0x150: "st",
    0x18d: "lea", 0x1c0: "bswap", 0x1f5: "not", 0x1ff: "crash",
}


def _legacy_instruction(data: bytes, pc: int) -> Instruction:
    lane = (pc - _LEGACY_BASE) % _TRIAD
    if lane not in (0, 8, 16, 24):
        raise ValueError("not a triad instruction boundary")
    size = 4 if lane == 24 else 8
    # On-disk bit order is indexed by dword position across the whole body.
    # Assemble the first lane as the low half, leaving the file bytes unchanged.
    word = 0
    for i in range(0, size, 4):
        rotation = ((pc - _LEGACY_BASE + i) // 4) % 32
        raw = int.from_bytes(data[i:i + 4], "little")
        bits = ~(raw >> rotation | raw << (32 - rotation)) & 0xffffffff
        word |= bits << (8 * i)
    if size == 4:
        action = (word >> 14) & 7
        text = {0: "sw.next", 1: "sw.complete",
                2: f"sw.branch uc_{word & 0xfff:04x}"}.get(action, f".seq {word:#010x}")
    elif (word >> 59) & 15 == 5:
        text = f"jcc cc{(word >> 54) & 31}, uc_{word & 0xfff:04x}"
    else:
        opcode = (word >> 54) & 511
        name = _LEGACY_OPS.get(opcode)
        if name is None:
            return Instruction(8, f".u64 {word:#018x}", unsupported=f"unknown opcode {opcode:#x}")
        source = f"r{(word >> 9) & 63}" if word & (1 << 23) else hex(word & 0xffff)
        first = f"r{(word >> 24) & 63}, " if word & (1 << 52) else ""
        text = f"{name}.{'bwdq'[(word >> 30) & 3]} r{(word >> 46) & 63}, {first}{source}"
    return Instruction(size, text, unsupported="triad listing only")


def _legacy(data: bytes, header: dict[str, object]) -> ArchitectureImage:
    count = data[10]
    end = 0x40 + count * _TRIAD
    if not count or len(data) < end:
        raise ValueError("empty or truncated K8/K10 triad table")
    matches = struct.unpack_from("<8I", data, 0x20)
    handlers = {f"uc_{0xc00 + 2 * i:04x}": word & 0xffff for i, word in enumerate(matches)
                if word & 0xffff != 0xffff and i * 2 < count}
    return ArchitectureImage(
        PREZEN, data[0x40:end], _legacy_instruction, base=_LEGACY_BASE, file_offset=0x40,
        regions=(_HEADER, FileRegion("matches", 0x20, 0x20, "u32le[8]"),
                 FileRegion("triads", 0x40, end - 0x40, f"stored triad[{count}]")),
        labels={_LEGACY_BASE + i * _TRIAD: f"uc_{0xc00 + i:04x}" for i in range(count)},
        metadata=dict(header, body_offset=0x40, match_words=matches, handlers=handlers,
                      triads=count, update_bytes=end, listing_bytes="stored"),
    )


def _profile(part: int) -> Architecture | None:
    if part in (0x80, 0x81, 0x82, 0x85):
        return ZEN1
    if part in (0x83, 0x84, 0x86, 0x87, 0x88, 0x89, 0x8a):
        return ZEN2
    if part in (0xb0, 0xb1, 0xb2, 0xb3, 0xb4, 0xb6, 0xb7, 0xbd):
        return ZEN5
    return None


@Plugin(name="Zenella", version="1.0.0", author="NeverD contributors",
        description="AMD update structure, disassembly and Zen 1/2 LowIR",
        type=PluginType.PROCESSOR)
class Zenella(ArchitecturePlugin):
    architectures = (ZEN1, ZEN2, ZEN5, PREZEN)

    def probe(self, data: bytes) -> str | None:
        # A matching signature alone is insufficient. Require the actual
        # header, family and complete supported file layout.
        try:
            return self.load(data, None).architecture.name
        except ValueError:
            return None

    def load(self, data: bytes, architecture: str | None) -> ArchitectureImage:
        if len(data) < 0x20:
            raise ValueError("truncated AMD update header")
        date, revision, loader = struct.unpack_from("<IIH", data)
        signature = int.from_bytes(data[0x18:0x1c], "little")
        part = (signature >> 8) & 255
        header: dict[str, object] = {
            "date": hex(date), "revision": hex(revision),
            "loader": hex(loader), "processor_signature": hex(signature),
            "processor_revision": hex(signature & 0xffff), "part": hex(part),
            "bios_revision": data[0x1c], "flags": hex(data[0x1d]),
        }
        if loader in (0x8000, 0x8003):
            if architecture not in (None, PREZEN.name):
                raise ValueError("legacy loader conflicts with selected architecture")
            if revision >> 24 > 3 and revision != 0xc0012102 and part >> 4 > 3:
                raise ValueError("unknown pre-Zen family")
            return _legacy(data, header)
        if len(data) < 0x328:
            raise ValueError("truncated AMD update options")
        autorun, encrypted, selector, copy = struct.unpack_from("<BBHI", data, 0x320)
        if encrypted:
            raise ValueError("encrypted body: no instruction interpretation available")
        detected = _profile(part)
        if architecture is not None:
            selected = next(a for a in self.architectures if a.name == architecture)
            if selected == PREZEN or (detected is not None and selected != detected):
                raise ValueError("selected architecture conflicts with update header")
        elif detected is not None:
            selected = detected
        else:
            raise ValueError("unknown processor revision; select --arch explicitly")
        header.update(autorun=autorun, layout=hex(selector), revision_copy=hex(copy),
                      selection="explicit" if architecture else "processor revision")
        if selected == ZEN5:
            if len(data) < 0x3820:
                raise ValueError("truncated Zen 5 update: need 0x3820 bytes")
            return _zen5(data[:0x3820], selector, header)
        if loader != 0x8004 or selector not in (0, 0x8004):
            raise ValueError("expected a Zen 1/2 0x8004 update layout")
        return _zen12(data, selected, header)
