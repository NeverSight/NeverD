"""Further AVR, M68000, SPARC and Xtensa operations for the example evaluators.

The core runners in isa_help_cpu_run.py cover the integer subsets that the first
examples used. This module adds the remaining operations those examples need,
taken from the architecture manuals: bit fields, BCD, MOVEM, CAS, SPARC VIS and
floating point, and the Xtensa windowed calls, MAC16, Boolean and floating-point
instructions. Privileged traps that never return stay outside the evaluator.
"""
from __future__ import annotations

import math
import re
import struct
from fractions import Fraction

try:
    import isa_help_cpu_run as cpu
except ImportError:
    from scripts import isa_help_cpu_run as cpu


def _f32(bits, endian):
    return struct.unpack(endian + "f", (bits & 0xFFFFFFFF).to_bytes(4, "big" if endian == ">" else "little"))[0]


def _p32(value, endian):
    return int.from_bytes(struct.pack(endian + "f", float(value)), "big" if endian == ">" else "little")


def _f64(bits):
    return struct.unpack(">d", (bits & 0xFFFFFFFFFFFFFFFF).to_bytes(8, "big"))[0]


def _p64(value):
    return int.from_bytes(struct.pack(">d", float(value)), "big")


def _signed(value, bits):
    sign = 1 << (bits - 1)
    value &= (1 << bits) - 1
    return value - (1 << bits) if value & sign else value


# --------------------------------------------------------------------------
# AVR
# --------------------------------------------------------------------------

def avr_step(self, cpu_state, program, labels, index):
    if cpu_state.skip:
        cpu_state.skip = False
        return index + 1
    text = program[index]
    mnemonic, _, rest = text.partition(" ")
    mnemonic = mnemonic.lower()
    ops = cpu.split_operands(rest) if rest else []
    nxt = index + 1
    if mnemonic in ("ijmp", "eijmp"):
        return self.pair(cpu_state, 30)
    if mnemonic in ("icall", "eicall"):
        cpu_state.memory.write(cpu_state.sp, 1, (nxt >> 8) & 0xFF)
        cpu_state.memory.write((cpu_state.sp - 1) & 0xFFFF, 1, nxt & 0xFF)
        cpu_state.sp = (cpu_state.sp - 2) & 0xFFFF
        return self.pair(cpu_state, 30)
    if mnemonic == "spm":
        address = self.pair(cpu_state, 30)
        cpu_state.memory.write(address, 1, cpu_state.r[0])
        cpu_state.memory.write((address + 1) & 0xFFFF, 1, cpu_state.r[1])
        if rest.strip().upper().startswith("Z+"):
            self.set_pair(cpu_state, 30, (address + 2) & 0xFFFF)
        return nxt
    if mnemonic == "des":
        _avr_des_round(cpu_state, cpu.immediate(ops[0]) if ops else 0)
        return nxt
    return AVR_STEP(self, cpu_state, program, labels, index)


# --------------------------------------------------------------------------
# M68000
# --------------------------------------------------------------------------

def _bcd_add(left, right, extend):
    low = (left & 0x0F) + (right & 0x0F) + extend
    high = (left >> 4) + (right >> 4)
    if low > 9:
        low += 6
        high += 1
    carry = 0
    if high > 9:
        high += 6
        carry = 1
    return ((high & 0x0F) << 4) | (low & 0x0F), carry


def _bcd_sub(left, right, extend):
    low = (left & 0x0F) - (right & 0x0F) - extend
    high = (left >> 4) - (right >> 4)
    borrow = 0
    if low < 0:
        low -= 6
        high -= 1
    if high < 0:
        high -= 6
        borrow = 1
    return ((high & 0x0F) << 4) | (low & 0x0F), borrow


def _m68k_regs(text):
    names = []
    for part in text.replace(" ", "").split("/"):
        if "-" in part:
            start, end = part.split("-", 1)
            kind, first = start[0], int(start[1])
            last = int(end[1])
            names.extend(f"{kind}{index}" for index in range(first, last + 1))
        else:
            names.append(part)
    return names


def _bitfield(text):
    match = re.fullmatch(r"(.+)\{([^:}]+):([^}]+)\}", text.replace(" ", ""))
    if not match:
        raise ValueError(f"unknown bit field {text!r}")
    return match.group(1), match.group(2), match.group(3)


def m68k_step(self, cpu_state, program, labels, index):
    text = program[index]
    mnemonic, _, rest = text.partition(" ")
    stem, width = self.sized(mnemonic.lower())
    ops = cpu.split_operands(rest) if rest else []
    nxt = index + 1

    if stem in ("abcd", "sbcd"):
        left = self.ea_read(cpu_state, ops[1], 1)
        right = self.ea_read(cpu_state, ops[0], 1)
        if stem == "abcd":
            result, carry = _bcd_add(left, right, cpu_state.flag("X"))
        else:
            result, carry = _bcd_sub(left, right, cpu_state.flag("X"))
        self.ea_write(cpu_state, ops[1], 1, result)
        cpu_state.set_flag("C", carry)
        cpu_state.set_flag("X", carry)
        if result:
            cpu_state.set_flag("Z", 0)
        return nxt
    if stem == "nbcd":
        value = self.ea_read(cpu_state, ops[0], 1)
        result, borrow = _bcd_sub(0, value, cpu_state.flag("X"))
        self.ea_write(cpu_state, ops[0], 1, result)
        cpu_state.set_flag("C", borrow)
        cpu_state.set_flag("X", borrow)
        if result:
            cpu_state.set_flag("Z", 0)
        return nxt
    if stem == "pack":
        source = self.ea_read(cpu_state, ops[0], 2)
        adjusted = (source + (cpu.immediate(ops[2]) & 0xFFFF)) & 0xFFFF
        packed = ((adjusted >> 4) & 0xF0) | (adjusted & 0x0F)
        _, index_d = self.reg(ops[1])
        cpu_state.d[index_d] = (cpu_state.d[index_d] & 0xFFFFFF00) | packed
        return nxt
    if stem == "unpk":
        source = self.ea_read(cpu_state, ops[0], 1)
        unpacked = ((source & 0xF0) << 4) | (source & 0x0F)
        result = (unpacked + (cpu.immediate(ops[2]) & 0xFFFF)) & 0xFFFF
        _, index_d = self.reg(ops[1])
        cpu_state.d[index_d] = (cpu_state.d[index_d] & 0xFFFF0000) | result
        return nxt
    if stem == "movem":
        size = 4 if width == 4 else 2
        first, second = ops
        if re.search(r"[da]\d", first, re.I) and not first.startswith("(") and not re.fullmatch(r"-?\d+\(.*\)", first):
            names = _m68k_regs(first)
            if second.startswith("-("):
                _, areg = self.reg(second[2:-1])
                for name in reversed(names):
                    cpu_state.a[areg] = (cpu_state.a[areg] - size) & 0xFFFFFFFF
                    kind, number = self.reg(name)
                    value = cpu_state.d[number] if kind == "d" else cpu_state.a[number]
                    cpu_state.memory.write(cpu_state.a[areg], size, value & ((1 << (8 * size)) - 1))
            else:
                address, _ = self.address(cpu_state, second, size)
                for name in names:
                    kind, number = self.reg(name)
                    value = cpu_state.d[number] if kind == "d" else cpu_state.a[number]
                    cpu_state.memory.write(address, size, value & ((1 << (8 * size)) - 1))
                    address = (address + size) & 0xFFFFFFFF
        else:
            names = _m68k_regs(second)
            post = first.endswith(")+")
            address, update = self.address(cpu_state, first, size)
            for name in names:
                value = cpu_state.memory.read(address, size)
                if size == 2:
                    value = self.sign(value, 2) & 0xFFFFFFFF
                kind, number = self.reg(name)
                if kind == "d":
                    cpu_state.d[number] = value
                else:
                    cpu_state.a[number] = value
                address = (address + size) & 0xFFFFFFFF
            if post and update is None:
                _, areg = self.reg(first[1:-2])
                cpu_state.a[areg] = address
            elif update is not None:
                cpu_state.a[update[0]] = address
        return nxt
    if stem == "movep":
        if re.fullmatch(r"%?d[0-7]", ops[0], re.I):
            _, dreg = self.reg(ops[0])
            address, _ = self.address(cpu_state, ops[1], 1)
            value = cpu_state.d[dreg]
            count = 4 if width == 4 else 2
            for offset in range(count):
                shift = 8 * (count - 1 - offset)
                cpu_state.memory.write(address + 2 * offset, 1, (value >> shift) & 0xFF)
        else:
            address, _ = self.address(cpu_state, ops[0], 1)
            _, dreg = self.reg(ops[1])
            count = 4 if width == 4 else 2
            value = 0
            for offset in range(count):
                value = (value << 8) | cpu_state.memory.read(address + 2 * offset, 1)
            if count == 2:
                cpu_state.d[dreg] = (cpu_state.d[dreg] & 0xFFFF0000) | value
            else:
                cpu_state.d[dreg] = value
        return nxt
    if stem == "cas":
        compare = self.ea_read(cpu_state, ops[0], width)
        update = self.ea_read(cpu_state, ops[1], width)
        memory = self.ea_read(cpu_state, ops[2], width)
        self.sub_flags(cpu_state, memory, compare, memory - compare, width, False)
        if memory == compare:
            self.ea_write(cpu_state, ops[2], width, update)
        else:
            self.ea_write(cpu_state, ops[0], width, memory)
        return nxt
    if stem == "cas2":
        # cas2 d0:d1, d2:d3, (a0):(a1)
        left, right = ops[0].split(":"), ops[1].split(":")
        addr1 = ops[2].strip("()")
        addr2 = ops[3].strip("()") if len(ops) > 3 else ops[2]
        if len(ops) == 3 and "):(" in ops[2]:
            addr1, addr2 = ops[2][1:-1].split("):(")
        c1, c2 = left
        u1, u2 = right
        m1 = cpu_state.memory.read(self.ea_read(cpu_state, addr1, 4), width)
        m2 = cpu_state.memory.read(self.ea_read(cpu_state, addr2, 4), width)
        v1, v2 = self.ea_read(cpu_state, c1, width), self.ea_read(cpu_state, c2, width)
        if m1 == v1 and m2 == v2:
            cpu_state.memory.write(self.ea_read(cpu_state, addr1, 4), width, self.ea_read(cpu_state, u1, width))
            cpu_state.memory.write(self.ea_read(cpu_state, addr2, 4), width, self.ea_read(cpu_state, u2, width))
            self.logic_flags(cpu_state, 0, width)
        else:
            self.ea_write(cpu_state, c1, width, m1)
            self.ea_write(cpu_state, c2, width, m2)
            self.sub_flags(cpu_state, m1, v1, m1 - v1, width, False)
        return nxt
    if stem in ("bfchg", "bfclr", "bfset", "bftst", "bfextu", "bfexts", "bfffo", "bfins"):
        return _m68k_bitfield(self, cpu_state, stem, ops, nxt)
    if stem in ("divsl", "divul"):
        divisor = self.ea_read(cpu_state, ops[0], 4)
        if divisor == 0:
            raise ValueError("division by zero")
        _, dreg = self.reg(ops[1])
        dividend = cpu_state.d[dreg]
        if stem == "divsl":
            quotient = int(self.sign(dividend, 4) / self.sign(divisor, 4))
            if not -0x80000000 <= quotient <= 0x7FFFFFFF:
                cpu_state.set_flag("V", 1)
                return nxt
        else:
            quotient = dividend // divisor
        cpu_state.d[dreg] = quotient & 0xFFFFFFFF
        self.logic_flags(cpu_state, quotient & 0xFFFFFFFF, 4)
        return nxt
    if stem == "chk":
        _, dreg = self.reg(ops[1])
        value = self.sign(cpu_state.d[dreg], width)
        bound = self.sign(self.ea_read(cpu_state, ops[0], width), width)
        if value < 0 or value > bound:
            raise ValueError("chk traps")
        cpu_state.set_flag("N", value < 0)
        return nxt
    if stem in ("chk2", "cmp2"):
        address, _ = self.address(cpu_state, ops[0], width)
        low = self.sign(cpu_state.memory.read(address, width), width)
        high = self.sign(cpu_state.memory.read(address + width, width), width)
        value = self.sign(self.ea_read(cpu_state, ops[1], 4 if ops[1][0] in "aA" else width), width)
        cpu_state.set_flag("Z", value == low or value == high)
        outside = value < low or value > high
        cpu_state.set_flag("C", outside)
        if stem == "chk2" and outside:
            raise ValueError("chk2 traps")
        return nxt
    if stem == "rtd":
        target = cpu_state.memory.read(cpu_state.a[7], 4)
        cpu_state.a[7] = (cpu_state.a[7] + 4 + self.sign(cpu.immediate(ops[0]), 2)) & 0xFFFFFFFF
        return (target - cpu.CODE) // 2
    if stem == "rtr":
        cpu_state.ccr = cpu_state.memory.read(cpu_state.a[7], 2) & 0x1F
        cpu_state.a[7] = (cpu_state.a[7] + 2) & 0xFFFFFFFF
        target = cpu_state.memory.read(cpu_state.a[7], 4)
        cpu_state.a[7] = (cpu_state.a[7] + 4) & 0xFFFFFFFF
        return (target - cpu.CODE) // 2
    if stem == "trapv":
        if cpu_state.flag("V"):
            raise ValueError("trapv traps")
        return nxt
    if stem.startswith("trap") and stem[4:] in cpu.M68K_COND:
        if cpu.M68K_COND[stem[4:]](cpu_state):
            raise ValueError(f"{stem} traps")
        return nxt
    if stem == "trap":
        raise ValueError("trap transfers control")
    if stem == "movec":
        left, right = ops[0].lower(), ops[1].lower()
        names = ("vbr", "sfc", "dfc", "cacr", "caar", "msp", "isp", "usp")
        if left in names:
            value = getattr(cpu_state, left, 0)
            kind, index = self.reg(ops[1])
            if kind == "d":
                cpu_state.d[index] = value & 0xFFFFFFFF
            else:
                cpu_state.a[index] = value & 0xFFFFFFFF
        elif right in names:
            kind, index = self.reg(ops[0])
            value = cpu_state.d[index] if kind == "d" else cpu_state.a[index]
            setattr(cpu_state, right, value & 0xFFFFFFFF)
        else:
            raise ValueError(f"unknown control register in {text!r}")
        return nxt
    if stem == "moves":
        size = width or 4
        source, dest = ops[0], ops[1]
        if re.fullmatch(r"[da][0-7]|sp", source, re.I):
            kind, index = self.reg(source)
            value = cpu_state.d[index] if kind == "d" else cpu_state.a[index]
            self.ea_write(cpu_state, dest, size, value)
        else:
            value = self.ea_read(cpu_state, source, size)
            kind, index = self.reg(dest)
            if kind == "d":
                mask = (1 << (8 * size)) - 1
                cpu_state.d[index] = (cpu_state.d[index] & ~mask) | (value & mask)
            else:
                cpu_state.a[index] = value & 0xFFFFFFFF
        return nxt
    if stem == "stop":
        cpu_state.sr = cpu.immediate(ops[0]) & 0xFFFF
        cpu_state.ccr = cpu_state.sr & 0x1F
        return nxt
    return M68K_STEP(self, cpu_state, program, labels, index)


def _m68k_field_value(self, cpu_state, ea, offset, width):
    if offset.startswith("d"):
        offset = self.ea_read(cpu_state, offset, 4)
    else:
        offset = cpu.immediate(offset)
    if width.startswith("d"):
        width = self.ea_read(cpu_state, width, 4) & 31
        width = 32 if width == 0 else width
    else:
        width = cpu.immediate(width)
        width = 32 if width == 0 else width
    if re.fullmatch(r"%?d[0-7]", ea, re.I):
        base = self.ea_read(cpu_state, ea, 4)
        offset %= 32
        value = ((base << offset) | (base >> (32 - offset))) & 0xFFFFFFFF if offset else base
        field = value >> (32 - width)
        return field, width, "reg", offset
    address, _ = self.address(cpu_state, ea, 1)
    bit_address = address * 8 + offset
    field = 0
    for bit in range(width):
        absolute = bit_address + bit
        byte = cpu_state.memory.read(absolute // 8, 1)
        field = (field << 1) | ((byte >> (7 - (absolute % 8))) & 1)
    return field, width, "mem", bit_address


def _m68k_write_field(self, cpu_state, ea, offset, width, field):
    if isinstance(offset, str):
        offset = self.ea_read(cpu_state, offset, 4) if offset.startswith("d") else cpu.immediate(offset)
    if isinstance(width, str):
        width = self.ea_read(cpu_state, width, 4) & 31 if width.startswith("d") else cpu.immediate(width)
        width = 32 if width == 0 else width
    if re.fullmatch(r"%?d[0-7]", ea, re.I):
        base = self.ea_read(cpu_state, ea, 4)
        offset %= 32
        mask = ((1 << width) - 1) << (32 - offset - width) if offset + width <= 32 else None
        if mask is None:
            raise ValueError("wrapped bit fields are not used in the examples")
        base = (base & ~mask) | ((field << (32 - offset - width)) & mask)
        self.ea_write(cpu_state, ea, 4, base)
        return
    address, _ = self.address(cpu_state, ea, 1)
    bit_address = address * 8 + offset
    for bit in range(width):
        absolute = bit_address + bit
        byte = cpu_state.memory.read(absolute // 8, 1)
        flag = (field >> (width - 1 - bit)) & 1
        shift = 7 - (absolute % 8)
        byte = (byte | (1 << shift)) if flag else (byte & ~(1 << shift))
        cpu_state.memory.write(absolute // 8, 1, byte)


def _m68k_bitfield(self, cpu_state, stem, ops, nxt):
    if stem == "bfins":
        source = ops[0]
        ea, offset, width = _bitfield(ops[1])
        field, width, _, _ = _m68k_field_value(self, cpu_state, ea, offset, width)
        value = self.ea_read(cpu_state, source, 4) & ((1 << width) - 1)
        _m68k_write_field(self, cpu_state, ea, offset if not str(offset).startswith("d") else str(self.ea_read(cpu_state, offset, 4)),
                          width if not str(width).startswith("d") else str(width), value)
        field = value
    else:
        ea, offset, width = _bitfield(ops[0])
        field, width, _, _ = _m68k_field_value(self, cpu_state, ea, offset, width)
        if stem in ("bfextu", "bfexts", "bfffo"):
            if stem == "bfexts":
                field = _signed(field, width) & 0xFFFFFFFF
            elif stem == "bfffo":
                found = width
                for bit in range(width):
                    if (field >> (width - 1 - bit)) & 1:
                        found = bit
                        break
                base = cpu.immediate(offset) if not str(offset).startswith("d") else self.ea_read(cpu_state, offset, 4)
                field = (base + found) & 0xFFFFFFFF
            self.ea_write(cpu_state, ops[1], 4, field)
        elif stem != "bftst":
            if stem == "bfchg":
                field ^= (1 << width) - 1
            elif stem == "bfclr":
                field = 0
            else:
                field = (1 << width) - 1
            _m68k_write_field(self, cpu_state, ea, offset, width, field)
    sign_bit = 1 << (width - 1)
    raw = field & ((1 << width) - 1) if stem != "bfexts" else field
    cpu_state.set_flag("N", (raw & sign_bit) != 0 if stem != "bfexts" else (field & 0x80000000) != 0)
    cpu_state.set_flag("Z", (field & ((1 << width) - 1)) == 0 if stem != "bfffo" else field == 0)
    cpu_state.set_flag("V", 0)
    cpu_state.set_flag("C", 0)
    return nxt


# --------------------------------------------------------------------------
# SPARC
# --------------------------------------------------------------------------

def _sparc_findex(name):
    return int(name.lstrip("%fF"))


def _sparc_dread(cpu_state, name):
    index = _sparc_findex(name)
    return (cpu_state.f[index] << 32) | cpu_state.f[index + 1]


def _sparc_dwrite(cpu_state, name, value):
    index = _sparc_findex(name)
    cpu_state.f[index] = (value >> 32) & 0xFFFFFFFF
    cpu_state.f[index + 1] = value & 0xFFFFFFFF


def sparc_execute(self, cpu_state, program, labels, index, delay):
    text = program[index]
    raw = text.replace(",", " ").split()
    mnemonic = raw[0].lower().split(",")[0]
    rest = text[len(raw[0]):].strip()
    if rest.startswith(","):
        rest = rest.split(" ", 1)[1] if " " in rest else ""
    ops = cpu.split_operands(rest) if rest else []
    handled = sparc_more(self, cpu_state, mnemonic, ops, program, labels, index, delay, text)
    if handled is not None:
        return handled
    return SPARC_EXECUTE(self, cpu_state, program, labels, index, delay)


def sparc_more(self, cpu_state, mnemonic, ops, program, labels, index, delay, text):
    nxt = index + 1
    annul = ",a" in text.split()[0]

    def done():
        return nxt if delay else nxt

    if mnemonic in ("fadds", "fsubs", "fmuls", "fdivs", "fabss", "fnegs", "fmovs",
                    "faddd", "fsubd", "fmuld", "fdivd", "fabsd", "fnegd", "fmovd"):
        return None
    if mnemonic in ("fnadds", "fnaddd", "fnmuls", "fnmuld", "fhadds", "fhaddd", "fhsubs", "fhsubd",
                    "fnhadds", "fnhaddd", "fsmuld", "fnsmuld", "fmovsn", "fmovdn"):
        _sparc_extra_float(cpu_state, mnemonic, ops)
        return done()
    if mnemonic in ("fsqrts", "fsqrtd", "fitos", "fitod", "fstoi", "fdtoi", "fstod", "fdtos",
                    "fxtos", "fxtod", "fstox", "fdtox"):
        _sparc_convert(cpu_state, mnemonic, ops)
        return done()
    if mnemonic in ("fcmpd", "fcmped", "fcmps", "fcmpes"):
        wide = mnemonic.endswith("d")
        left = _f64(_sparc_dread(cpu_state, ops[0])) if wide else _f32(cpu_state.f[_sparc_findex(ops[0])], ">")
        right = _f64(_sparc_dread(cpu_state, ops[1])) if wide else _f32(cpu_state.f[_sparc_findex(ops[1])], ">")
        if math.isnan(left) or math.isnan(right):
            cpu_state.fcc = 3
        elif left == right:
            cpu_state.fcc = 0
        elif left < right:
            cpu_state.fcc = 1
        else:
            cpu_state.fcc = 2
        return done()
    if mnemonic in ("fba", "fbn", "fbu", "fbg", "fbug", "fbl", "fbul", "fblg", "fbne",
                    "fbe", "fbue", "fbge", "fbuge", "fble", "fbule", "fbo"):
        fcc = getattr(cpu_state, "fcc", 0)
        taken = {
            "fba": True, "fbn": False, "fbu": fcc == 3, "fbg": fcc == 2, "fbug": fcc in (2, 3),
            "fbl": fcc == 1, "fbul": fcc in (1, 3), "fblg": fcc in (1, 2), "fbne": fcc != 0,
            "fbe": fcc == 0, "fbue": fcc in (0, 3), "fbge": fcc in (0, 2), "fbuge": fcc != 1,
            "fble": fcc in (0, 1), "fbule": fcc != 2, "fbo": fcc != 3,
        }[mnemonic]
        target = self.target(labels, ops[0])
        if not delay:
            return target if taken else nxt
        return self.delayed(cpu_state, program, labels, nxt, target if taken else nxt, annul, taken)
    if mnemonic.startswith("fmovr") and "invalid" not in mnemonic:
        return _sparc_fmovr(self, cpu_state, mnemonic, ops, done)
    if mnemonic in ("movu", "movg", "movug", "movl", "movul", "movlg", "movne", "movue",
                    "movge", "movuge", "movle", "movule", "movo"):
        fcc = getattr(cpu_state, "fcc", 0)
        take = {
            "u": fcc == 3, "g": fcc == 2, "ug": fcc in (2, 3), "l": fcc == 1, "ul": fcc in (1, 3),
            "lg": fcc in (1, 2), "ne": fcc != 0, "e": fcc == 0, "ue": fcc in (0, 3),
            "ge": fcc in (0, 2), "uge": fcc != 1, "le": fcc in (0, 1), "ule": fcc != 2,
            "o": fcc != 3, "a": True, "n": False,
        }[mnemonic[3:]]
        if take:
            self.write_reg(cpu_state, ops[1], self.operand(cpu_state, ops[0]))
        return done()
    if mnemonic.startswith("fmov") and mnemonic[4:] in ("u", "g", "ug", "l", "ul", "lg", "ne", "e", "ue", "ge", "uge", "le", "ule", "o"):
        fcc = getattr(cpu_state, "fcc", 0)
        take = {
            "u": fcc == 3, "g": fcc == 2, "ug": fcc in (2, 3), "l": fcc == 1, "ul": fcc in (1, 3),
            "lg": fcc in (1, 2), "ne": fcc != 0, "e": fcc == 0, "ue": fcc in (0, 3),
            "ge": fcc in (0, 2), "uge": fcc != 1, "le": fcc in (0, 1), "ule": fcc != 2, "o": fcc != 3,
        }[mnemonic[4:]]
        if take:
            if mnemonic.endswith("d") or "d" in mnemonic[4:]:
                pass
            cpu_state.f[_sparc_findex(ops[1])] = cpu_state.f[_sparc_findex(ops[0])]
        return done()
    if mnemonic in ("cas", "casa", "casl", "casx", "casxa", "casxl"):
        width = 8 if "x" in mnemonic else 4
        address = self.address(cpu_state, ops[0])
        current = cpu_state.memory.read(address, width)
        if mnemonic.endswith("l"):
            data = bytes(cpu_state.memory.bytes.get(address + offset, 0) for offset in range(width))
            current = int.from_bytes(data, "little")
        compare = self.read_reg(cpu_state, ops[1]) & ((1 << (8 * width)) - 1)
        if current == compare:
            stored = self.read_reg(cpu_state, ops[2])
            if mnemonic.endswith("l"):
                raw = (stored & ((1 << (8 * width)) - 1)).to_bytes(width, "little")
                for offset, byte in enumerate(raw):
                    cpu_state.memory.bytes[address + offset] = byte
            else:
                cpu_state.memory.write(address, width, stored)
        self.write_reg(cpu_state, ops[2], current)
        return done()
    if mnemonic in ("taddcc", "tsubcc", "taddcctv", "tsubcctv"):
        left, right = self.operand(cpu_state, ops[0]), self.operand(cpu_state, ops[1])
        result = left + right if mnemonic.startswith("tadd") else left - right
        tagged = (left & 3) or (right & 3)
        if mnemonic.startswith("tadd"):
            result32 = self.set_icc_add(cpu_state, left, right, result)
        else:
            result32 = self.set_icc_sub(cpu_state, left, right, result)
        overflow = cpu_state.flag("V") or tagged
        if tagged:
            cpu_state.set_flag("V", 1)
        if mnemonic.endswith("tv") and overflow:
            raise ValueError(f"{mnemonic} traps")
        self.write_reg(cpu_state, ops[2], result32)
        return done()
    if mnemonic == "mulscc":
        left = self.read_reg(cpu_state, ops[0])
        right = self.operand(cpu_state, ops[1])
        shifted = ((cpu_state.flag("N") ^ cpu_state.flag("V")) << 31) | (left >> 1)
        addend = right if (cpu_state.y & 1) else 0
        result = self.set_icc_add(cpu_state, shifted, addend, shifted + addend)
        cpu_state.y = ((left & 1) << 31) | (cpu_state.y >> 1)
        self.write_reg(cpu_state, ops[2], result)
        return done()
    if mnemonic in ("addxc", "addxccc"):
        left, right = self.operand(cpu_state, ops[0]), self.operand(cpu_state, ops[1])
        result = left + right + cpu_state.flag("C")
        if mnemonic.endswith("cc"):
            result = self.set_icc_add(cpu_state, left, right + cpu_state.flag("C"), result)
        self.write_reg(cpu_state, ops[2], result & 0xFFFFFFFF)
        return done()
    if mnemonic == "lzcnt":
        value = self.operand(cpu_state, ops[0]) & 0xFFFFFFFF
        self.write_reg(cpu_state, ops[1], 32 if value == 0 else 32 - value.bit_length())
        return done()
    if mnemonic == "tst":
        self.set_icc_logic(cpu_state, self.operand(cpu_state, ops[0]))
        return done()
    if mnemonic in ("umulxhi", "xmulxhi"):
        left = self.operand(cpu_state, ops[0]) & 0xFFFFFFFFFFFFFFFF
        right = self.operand(cpu_state, ops[1]) & 0xFFFFFFFFFFFFFFFF
        if mnemonic == "xmulxhi":
            product = _signed(left, 64) * _signed(right, 64)
        else:
            product = left * right
        self.write_reg(cpu_state, ops[2], (product >> 64) & 0xFFFFFFFFFFFFFFFF)
        return done()
    if mnemonic == "xmulx":
        left = _signed(self.operand(cpu_state, ops[0]), 64)
        right = _signed(self.operand(cpu_state, ops[1]), 64)
        self.write_reg(cpu_state, ops[2], (left * right) & 0xFFFFFFFFFFFFFFFF)
        return done()
    if mnemonic.startswith("t") and (mnemonic[1:] in cpu.SPARC_COND or mnemonic in ("ta", "tn")):
        cond = "a" if mnemonic == "ta" else "n" if mnemonic == "tn" else mnemonic[1:]
        if cpu.SPARC_COND[cond](cpu_state):
            raise ValueError(f"{mnemonic} traps")
        return done()
    if mnemonic in ("ldq", "ldqa", "stq", "stqa"):
        if mnemonic.startswith("ld"):
            address = self.address(cpu_state, ops[0])
            index = _sparc_findex(ops[1])
            for offset in range(4):
                cpu_state.f[index + offset] = cpu_state.memory.read(address + 4 * offset, 4)
        else:
            index = _sparc_findex(ops[0])
            address = self.address(cpu_state, ops[1])
            for offset in range(4):
                cpu_state.memory.write(address + 4 * offset, 4, cpu_state.f[index + offset])
        return done()
    if mnemonic in ("flush", "flushw", "stbar", "prefetch", "nop"):
        return None if mnemonic == "nop" else done()
    if mnemonic in ("array8", "array16", "array32"):
        packed = self.read_reg(cpu_state, ops[0])
        size = self.operand(cpu_state, ops[1]) & 7
        if size > 5:
            size = 5
        offset = _sparc_array8(packed, size)
        shift = {"array8": 0, "array16": 1, "array32": 2}[mnemonic]
        self.write_reg(cpu_state, ops[2], offset << shift)
        return done()
    if mnemonic in ("cmask8", "cmask16", "cmask32"):
        bits = self.operand(cpu_state, ops[0])
        cpu_state.gsr_mask = _sparc_cmask(mnemonic, bits)
        return done()
    if mnemonic in ("smac", "umac"):
        left = self.operand(cpu_state, ops[0]) & 0xFFFF
        right = self.operand(cpu_state, ops[1]) & 0xFFFF
        if mnemonic == "smac":
            product = _signed(left, 16) * _signed(right, 16)
        else:
            product = left * right
        acc = ((cpu_state.y & 0xFF) << 32) | (getattr(cpu_state, "asr18", 0) & 0xFFFFFFFF)
        acc = (acc + product) & ((1 << 40) - 1)
        cpu_state.y = (cpu_state.y & ~0xFF) | ((acc >> 32) & 0xFF)
        cpu_state.asr18 = acc & 0xFFFFFFFF
        self.write_reg(cpu_state, ops[2], acc & 0xFFFFFFFF)
        return done()
    if mnemonic == "movstouw":
        self.write_reg(cpu_state, ops[1], cpu_state.f[_sparc_findex(ops[0])] & 0xFFFFFFFF)
        return done()
    if mnemonic == "movstosw":
        self.write_reg(cpu_state, ops[1], _signed(cpu_state.f[_sparc_findex(ops[0])], 32) & 0xFFFFFFFFFFFFFFFF)
        return done()
    if mnemonic == "movdtox":
        self.write_reg(cpu_state, ops[1], _sparc_dread(cpu_state, ops[0]))
        return done()
    if mnemonic == "movwtos":
        cpu_state.f[_sparc_findex(ops[1])] = self.operand(cpu_state, ops[0]) & 0xFFFFFFFF
        return done()
    if mnemonic == "movxtod":
        _sparc_dwrite(cpu_state, ops[1], self.read_reg(cpu_state, ops[0]))
        return done()
    if mnemonic in ("fmovq", "fnegq", "fabsq", "fmovqn"):
        source = _sparc_findex(ops[0])
        dest = _sparc_findex(ops[1])
        words = [cpu_state.f[source + offset] for offset in range(4)]
        if mnemonic in ("fnegq", "fmovqn"):
            words[0] ^= 0x80000000
        elif mnemonic == "fabsq":
            words[0] &= 0x7FFFFFFF
        for offset, word in enumerate(words):
            cpu_state.f[dest + offset] = word
        return done()
    if mnemonic in VIS_OPS:
        VIS_OPS[mnemonic](self, cpu_state, ops)
        return done()
    extra = _sparc_rest(self, cpu_state, mnemonic, ops, program, labels, index, delay, text, annul, done)
    if extra is not None:
        return extra
    return None


def _sparc_extra_float(cpu_state, mnemonic, ops):
    dest = ops[-1]
    if mnemonic == "fmovsn":
        cpu_state.f[_sparc_findex(dest)] = cpu_state.f[_sparc_findex(ops[0])] ^ 0x80000000
        return
    if mnemonic == "fmovdn":
        value = _sparc_dread(cpu_state, ops[0]) ^ 0x8000000000000000
        _sparc_dwrite(cpu_state, dest, value)
        return
    wide = mnemonic.endswith("d")
    left = _f64(_sparc_dread(cpu_state, ops[0])) if wide else _f32(cpu_state.f[_sparc_findex(ops[0])], ">")
    right = _f64(_sparc_dread(cpu_state, ops[1])) if wide else _f32(cpu_state.f[_sparc_findex(ops[1])], ">")
    if mnemonic in ("fnadds", "fnaddd"):
        result = -(left + right)
    elif mnemonic in ("fnmuls", "fnmuld"):
        result = -(left * right)
    elif mnemonic in ("fhadds", "fhaddd"):
        result = (left + right) / 2
    elif mnemonic in ("fhsubs", "fhsubd"):
        result = (left - right) / 2
    elif mnemonic in ("fnhadds", "fnhaddd"):
        result = -((left + right) / 2)
    elif mnemonic == "fsmuld":
        _sparc_dwrite(cpu_state, dest, _p64(left * right))
        return
    else:
        _sparc_dwrite(cpu_state, dest, _p64(-(left * right)))
        return
    if wide:
        _sparc_dwrite(cpu_state, dest, _p64(result))
    else:
        cpu_state.f[_sparc_findex(dest)] = _p32(result, ">")


def _sparc_fmovr(self, cpu_state, mnemonic, ops, done):
    # fmovrsz %f0, %g1, %f2 : copy when the integer register meets the test.
    kind = "s" if "rs" in mnemonic else "d" if "rd" in mnemonic else "q"
    test = mnemonic.split(kind, 1)[1] if kind != "q" else mnemonic[6:]
    if mnemonic.startswith("fmovrs"):
        test = mnemonic[6:]
    elif mnemonic.startswith("fmovrd"):
        test = mnemonic[6:]
    else:
        test = mnemonic[6:]
    value = self.signed32(self.read_reg(cpu_state, ops[1]))
    tests = {"z": value == 0, "lez": value <= 0, "lz": value < 0,
             "nz": value != 0, "gz": value > 0, "gez": value >= 0}
    if test not in tests:
        return None
    if tests[test]:
        if mnemonic.startswith("fmovrd"):
            _sparc_dwrite(cpu_state, ops[2], _sparc_dread(cpu_state, ops[0]))
        elif mnemonic.startswith("fmovrq"):
            source, dest = _sparc_findex(ops[0]), _sparc_findex(ops[2])
            for offset in range(4):
                cpu_state.f[dest + offset] = cpu_state.f[source + offset]
        else:
            cpu_state.f[_sparc_findex(ops[2])] = cpu_state.f[_sparc_findex(ops[0])]
    return done()


def _sparc_convert(cpu_state, mnemonic, ops):
    src, dest = ops[0], ops[1]
    if mnemonic == "fsqrts":
        cpu_state.f[_sparc_findex(dest)] = _p32(math.sqrt(_f32(cpu_state.f[_sparc_findex(src)], ">")), ">")
    elif mnemonic == "fsqrtd":
        _sparc_dwrite(cpu_state, dest, _p64(math.sqrt(_f64(_sparc_dread(cpu_state, src)))))
    elif mnemonic == "fitos":
        cpu_state.f[_sparc_findex(dest)] = _p32(float(_signed(cpu_state.f[_sparc_findex(src)], 32)), ">")
    elif mnemonic == "fitod":
        _sparc_dwrite(cpu_state, dest, _p64(float(_signed(cpu_state.f[_sparc_findex(src)], 32))))
    elif mnemonic == "fstoi":
        cpu_state.f[_sparc_findex(dest)] = int(_f32(cpu_state.f[_sparc_findex(src)], ">")) & 0xFFFFFFFF
    elif mnemonic == "fdtoi":
        cpu_state.f[_sparc_findex(dest)] = int(_f64(_sparc_dread(cpu_state, src))) & 0xFFFFFFFF
    elif mnemonic == "fstod":
        _sparc_dwrite(cpu_state, dest, _p64(_f32(cpu_state.f[_sparc_findex(src)], ">")))
    elif mnemonic == "fdtos":
        cpu_state.f[_sparc_findex(dest)] = _p32(_f64(_sparc_dread(cpu_state, src)), ">")
    elif mnemonic == "fxtos":
        cpu_state.f[_sparc_findex(dest)] = _p32(float(_signed(_sparc_dread(cpu_state, src), 64)), ">")
    elif mnemonic == "fxtod":
        _sparc_dwrite(cpu_state, dest, _p64(float(_signed(_sparc_dread(cpu_state, src), 64))))
    elif mnemonic == "fstox":
        _sparc_dwrite(cpu_state, dest, int(_f32(cpu_state.f[_sparc_findex(src)], ">")) & 0xFFFFFFFFFFFFFFFF)
    elif mnemonic == "fdtox":
        _sparc_dwrite(cpu_state, dest, int(_f64(_sparc_dread(cpu_state, src))) & 0xFFFFFFFFFFFFFFFF)


def _lanes(value, width, count):
    mask = (1 << width) - 1
    return [((value >> (width * (count - 1 - index))) & mask) for index in range(count)]


def _pack_lanes(lanes, width):
    value = 0
    for lane in lanes:
        value = (value << width) | (lane & ((1 << width) - 1))
    return value


def _vis_logic(cpu_state, ops, wide, fn):
    if wide:
        left, right = _sparc_dread(cpu_state, ops[0]), _sparc_dread(cpu_state, ops[1]) if len(ops) > 2 else 0
        _sparc_dwrite(cpu_state, ops[-1], fn(left, right) & 0xFFFFFFFFFFFFFFFF)
    else:
        left = cpu_state.f[_sparc_findex(ops[0])]
        right = cpu_state.f[_sparc_findex(ops[1])] if len(ops) > 2 else 0
        cpu_state.f[_sparc_findex(ops[-1])] = fn(left, right) & 0xFFFFFFFF


def _vis_partition(cpu_state, ops, width, fn):
    count = 64 // width
    left = _lanes(_sparc_dread(cpu_state, ops[0]), width, count)
    right = _lanes(_sparc_dread(cpu_state, ops[1]), width, count)
    _sparc_dwrite(cpu_state, ops[2], _pack_lanes([fn(a, b) for a, b in zip(left, right)], width))


def _build_vis():
    ops = {}
    def logic(name, wide, fn):
        ops[name] = lambda self, cpu_state, operands, wide=wide, fn=fn: _vis_logic(cpu_state, operands, wide, fn)
    for suffix, wide in (("", True), ("s", False)):
        logic("fand" + suffix, wide, lambda a, b: a & b)
        logic("fandnot1" + suffix, wide, lambda a, b: (~a) & b)
        logic("fandnot2" + suffix, wide, lambda a, b: a & (~b))
        logic("for" + suffix, wide, lambda a, b: a | b)
        logic("fornot1" + suffix, wide, lambda a, b: (~a) | b)
        logic("fornot2" + suffix, wide, lambda a, b: a | (~b))
        logic("fxor" + suffix, wide, lambda a, b: a ^ b)
        logic("fxnor" + suffix, wide, lambda a, b: ~(a ^ b))
        logic("fnand" + suffix, wide, lambda a, b: ~(a & b))
        logic("fnor" + suffix, wide, lambda a, b: ~(a | b))
        ops["fnot1" + suffix] = lambda self, cpu_state, operands, wide=wide: _vis_logic(
            cpu_state, [operands[0], operands[0], operands[1]], wide, lambda a, b: ~a)
        ops["fnot2" + suffix] = lambda self, cpu_state, operands, wide=wide: _vis_logic(
            cpu_state, [operands[0], operands[0], operands[1]], wide, lambda a, b: ~a)
        ops["fsrc1" + suffix] = lambda self, cpu_state, operands, wide=wide: _vis_logic(
            cpu_state, [operands[0], operands[0], operands[1]], wide, lambda a, b: a)
        ops["fsrc2" + suffix] = lambda self, cpu_state, operands, wide=wide: _vis_logic(
            cpu_state, [operands[0], operands[0], operands[1]], wide, lambda a, b: a)
        ops["fzero" + suffix] = lambda self, cpu_state, operands, wide=wide: (
            _sparc_dwrite(cpu_state, operands[0], 0) if wide else cpu_state.f.__setitem__(_sparc_findex(operands[0]), 0))
        ops["fone" + suffix] = lambda self, cpu_state, operands, wide=wide: (
            _sparc_dwrite(cpu_state, operands[0], 0xFFFFFFFFFFFFFFFF) if wide
            else cpu_state.f.__setitem__(_sparc_findex(operands[0]), 0xFFFFFFFF))
    def part(name, width, fn):
        ops[name] = lambda self, cpu_state, operands, width=width, fn=fn: _vis_partition(cpu_state, operands, width, fn)
    part("fpadd16", 16, lambda a, b: (a + b) & 0xFFFF)
    part("fpsub16", 16, lambda a, b: (a - b) & 0xFFFF)
    part("fpadd32", 32, lambda a, b: (a + b) & 0xFFFFFFFF)
    part("fpsub32", 32, lambda a, b: (a - b) & 0xFFFFFFFF)
    ops["fpadd16s"] = lambda self, cpu_state, operands: _vis_single_part(cpu_state, operands, 16, lambda a, b: (a + b) & 0xFFFF)
    ops["fpsub16s"] = lambda self, cpu_state, operands: _vis_single_part(cpu_state, operands, 16, lambda a, b: (a - b) & 0xFFFF)
    ops["fpadd32s"] = lambda self, cpu_state, operands: cpu_state.f.__setitem__(
        _sparc_findex(operands[2]), (cpu_state.f[_sparc_findex(operands[0])] + cpu_state.f[_sparc_findex(operands[1])]) & 0xFFFFFFFF)
    ops["fpsub32s"] = lambda self, cpu_state, operands: cpu_state.f.__setitem__(
        _sparc_findex(operands[2]), (cpu_state.f[_sparc_findex(operands[0])] - cpu_state.f[_sparc_findex(operands[1])]) & 0xFFFFFFFF)
    ops["fpadd64"] = lambda self, cpu_state, operands: _sparc_dwrite(
        cpu_state, operands[2], (_sparc_dread(cpu_state, operands[0]) + _sparc_dread(cpu_state, operands[1])) & 0xFFFFFFFFFFFFFFFF)

    def compare(name, width, pred):
        def run(self, cpu_state, operands, width=width, pred=pred):
            count = 64 // width
            left = _lanes(_sparc_dread(cpu_state, operands[0]), width, count)
            right = _lanes(_sparc_dread(cpu_state, operands[1]), width, count)
            bits = 0
            for index, (a, b) in enumerate(zip(left, right)):
                if pred(_signed(a, width), _signed(b, width)):
                    bits |= 1 << (count - 1 - index)
            self.write_reg(cpu_state, operands[2], bits)
        ops[name] = run
    compare("fcmpeq16", 16, lambda a, b: a == b)
    compare("fcmpne16", 16, lambda a, b: a != b)
    compare("fcmpgt16", 16, lambda a, b: a > b)
    compare("fcmple16", 16, lambda a, b: a <= b)
    compare("fcmpeq32", 32, lambda a, b: a == b)
    compare("fcmpne32", 32, lambda a, b: a != b)
    compare("fcmpgt32", 32, lambda a, b: a > b)
    compare("fcmple32", 32, lambda a, b: a <= b)

    def shift(name, width, kind):
        def run(self, cpu_state, operands, width=width, kind=kind):
            count = 64 // width
            amount = self.operand(cpu_state, operands[1])
            lanes = _lanes(_sparc_dread(cpu_state, operands[0]), width, count)
            out = []
            for lane in lanes:
                if kind == "sll":
                    out.append((lane << (amount & (width - 1))) & ((1 << width) - 1))
                elif kind == "srl":
                    out.append(lane >> (amount & (width - 1)))
                elif kind == "sra":
                    out.append(_signed(lane, width) >> (amount & (width - 1)) & ((1 << width) - 1))
                else:
                    shifted = _signed(lane, width) << (amount & (width - 1))
                    limit = (1 << (width - 1)) - 1
                    out.append(max(-limit - 1, min(limit, shifted)) & ((1 << width) - 1))
            _sparc_dwrite(cpu_state, operands[2], _pack_lanes(out, width))
        ops[name] = run
    for width, tag in ((16, "16"), (32, "32")):
        shift("fsll" + tag, width, "sll")
        shift("fsrl" + tag, width, "srl")
        shift("fsra" + tag, width, "sra")
        shift("fslas" + tag, width, "slas")

    def alignaddr(self, cpu_state, operands, little=False):
        total = (self.operand(cpu_state, operands[0]) + self.operand(cpu_state, operands[1])) & 0xFFFFFFFF
        align = total & 7
        if little:
            align = (-align) & 7
        cpu_state.gsr_align = align
        self.write_reg(cpu_state, operands[2], total & ~7)
    ops["alignaddr"] = lambda self, cpu_state, operands: alignaddr(self, cpu_state, operands, False)
    ops["alignaddrl"] = lambda self, cpu_state, operands: alignaddr(self, cpu_state, operands, True)

    def faligndata(self, cpu_state, operands):
        joined = (_sparc_dread(cpu_state, operands[0]) << 64) | _sparc_dread(cpu_state, operands[1])
        shift = 8 * (8 - getattr(cpu_state, "gsr_align", 0))
        _sparc_dwrite(cpu_state, operands[2], (joined >> shift) & 0xFFFFFFFFFFFFFFFF)
    ops["faligndata"] = faligndata

    def bmask(self, cpu_state, operands):
        total = (self.operand(cpu_state, operands[0]) + self.operand(cpu_state, operands[1])) & 0xFFFFFFFF
        cpu_state.gsr_mask = total
        self.write_reg(cpu_state, operands[2], total)
    ops["bmask"] = bmask

    def bshuffle(self, cpu_state, operands):
        joined = (_sparc_dread(cpu_state, operands[0]) << 64) | _sparc_dread(cpu_state, operands[1])
        mask = getattr(cpu_state, "gsr_mask", 0)
        result = 0
        for index in range(8):
            select = (mask >> (28 - 4 * index)) & 0xF
            byte = (joined >> (8 * (15 - select))) & 0xFF
            result = (result << 8) | byte
        _sparc_dwrite(cpu_state, operands[2], result)
    ops["bshuffle"] = bshuffle

    def pdist(self, cpu_state, operands):
        left = _lanes(_sparc_dread(cpu_state, operands[0]), 8, 8)
        right = _lanes(_sparc_dread(cpu_state, operands[1]), 8, 8)
        total = _sparc_dread(cpu_state, operands[2]) + sum(abs(a - b) for a, b in zip(left, right))
        _sparc_dwrite(cpu_state, operands[2], total & 0xFFFFFFFFFFFFFFFF)
    ops["pdist"] = pdist
    ops["pdistn"] = pdist

    def fexpand(self, cpu_state, operands):
        pixels = _lanes(cpu_state.f[_sparc_findex(operands[0])], 8, 4)
        _sparc_dwrite(cpu_state, operands[1], _pack_lanes([pixel << 4 for pixel in pixels], 16))
    ops["fexpand"] = fexpand

    def fpmerge(self, cpu_state, operands):
        left = _lanes(cpu_state.f[_sparc_findex(operands[0])], 8, 4)
        right = _lanes(cpu_state.f[_sparc_findex(operands[1])], 8, 4)
        merged = []
        for a, b in zip(left, right):
            merged.extend((a, b))
        _sparc_dwrite(cpu_state, operands[2], _pack_lanes(merged, 8))
    ops["fpmerge"] = fpmerge

    def fpack16(self, cpu_state, operands):
        scale = getattr(cpu_state, "gsr_scale", 0) & 0xF
        lanes = _lanes(_sparc_dread(cpu_state, operands[0]), 16, 4)
        pixels = []
        for lane in lanes:
            scaled = (_signed(lane, 16) << scale)
            integer = scaled >> 7
            pixels.append(0 if integer < 0 else 255 if integer > 255 else integer)
        cpu_state.f[_sparc_findex(operands[1])] = _pack_lanes(pixels, 8)
    ops["fpack16"] = fpack16

    def edge(name, size, little, codes):
        def run(self, cpu_state, operands, size=size, little=little, codes=codes):
            left = self.operand(cpu_state, operands[0])
            right = self.operand(cpu_state, operands[1])
            mask = _edge_mask(left, right, size, little)
            self.write_reg(cpu_state, operands[2], mask)
            if codes:
                self.set_icc_sub(cpu_state, left, right, left - right)
        ops[name] = run
    for size, tag in ((8, "8"), (16, "16"), (32, "32")):
        edge("edge" + tag, size, False, True)
        edge("edge" + tag + "n", size, False, False)
        edge("edge" + tag + "l", size, True, True)
        edge("edge" + tag + "ln", size, True, False)

    def fmul8x16(self, cpu_state, operands, half=None):
        pixels = _lanes(cpu_state.f[_sparc_findex(operands[0])], 8, 4)
        fixed = _lanes(_sparc_dread(cpu_state, operands[1]), 16, 4)
        if half == "au":
            fixed = [_signed(cpu_state.f[_sparc_findex(operands[1])] >> 16, 16)] * 4
            pixels = _lanes(cpu_state.f[_sparc_findex(operands[0])], 8, 4)
        elif half == "al":
            fixed = [_signed(cpu_state.f[_sparc_findex(operands[1])] & 0xFFFF, 16)] * 4
        else:
            fixed = [_signed(value, 16) for value in fixed]
        products = []
        for pixel, coeff in zip(pixels, fixed):
            product = pixel * coeff
            products.append((product >> 8) & 0xFFFF)
        _sparc_dwrite(cpu_state, operands[2], _pack_lanes(products, 16))
    ops["fmul8x16"] = lambda self, cpu_state, operands: fmul8x16(self, cpu_state, operands)
    ops["fmul8x16au"] = lambda self, cpu_state, operands: fmul8x16(self, cpu_state, operands, "au")
    ops["fmul8x16al"] = lambda self, cpu_state, operands: fmul8x16(self, cpu_state, operands, "al")

    def fchksm16(self, cpu_state, operands):
        left = _lanes(_sparc_dread(cpu_state, operands[0]), 16, 4)
        right = _lanes(_sparc_dread(cpu_state, operands[1]), 16, 4)
        out = []
        for a, b in zip(left, right):
            total = a + b
            if total > 0xFFFF:
                total = (total & 0xFFFF) + 1
            out.append(total & 0xFFFF)
        _sparc_dwrite(cpu_state, operands[2], _pack_lanes(out, 16))
    ops["fchksm16"] = fchksm16

    def fmean16(self, cpu_state, operands):
        left = _lanes(_sparc_dread(cpu_state, operands[0]), 16, 4)
        right = _lanes(_sparc_dread(cpu_state, operands[1]), 16, 4)
        out = [((_signed(a, 16) + _signed(b, 16) + 1) >> 1) & 0xFFFF for a, b in zip(left, right)]
        _sparc_dwrite(cpu_state, operands[2], _pack_lanes(out, 16))
    ops["fmean16"] = fmean16

    def fmul8sux16(self, cpu_state, operands):
        left = _lanes(_sparc_dread(cpu_state, operands[0]), 16, 4)
        right = _lanes(_sparc_dread(cpu_state, operands[1]), 16, 4)
        out = [((_signed(a >> 8, 8) * _signed(b, 16)) + 0x80) >> 8 & 0xFFFF for a, b in zip(left, right)]
        _sparc_dwrite(cpu_state, operands[2], _pack_lanes(out, 16))
    ops["fmul8sux16"] = fmul8sux16

    def fmul8ulx16(self, cpu_state, operands):
        left = _lanes(_sparc_dread(cpu_state, operands[0]), 16, 4)
        right = _lanes(_sparc_dread(cpu_state, operands[1]), 16, 4)
        out = [(((a & 0xFF) * _signed(b, 16)) + 0x8000) >> 16 & 0xFFFF for a, b in zip(left, right)]
        _sparc_dwrite(cpu_state, operands[2], _pack_lanes(out, 16))
    ops["fmul8ulx16"] = fmul8ulx16

    def fmuld8sux16(self, cpu_state, operands):
        left = cpu_state.f[_sparc_findex(operands[0])]
        right = cpu_state.f[_sparc_findex(operands[1])]
        high = ((_signed(left >> 16, 16) & ~0xFF) * _signed(right >> 16, 16)) & 0xFFFFFFFF
        low = ((_signed(left, 16) & ~0xFF) * _signed(right, 16)) & 0xFFFFFFFF
        _sparc_dwrite(cpu_state, operands[2], (high << 32) | low)
    ops["fmuld8sux16"] = fmuld8sux16

    def fmuld8ulx16(self, cpu_state, operands):
        left = cpu_state.f[_sparc_findex(operands[0])]
        right = cpu_state.f[_sparc_findex(operands[1])]
        high = (((left >> 16) & 0xFF) * _signed(right >> 16, 16)) & 0xFFFFFFFF
        low = ((left & 0xFF) * _signed(right, 16)) & 0xFFFFFFFF
        _sparc_dwrite(cpu_state, operands[2], (high << 32) | low)
    ops["fmuld8ulx16"] = fmuld8ulx16

    def fpack32(self, cpu_state, operands):
        scale = getattr(cpu_state, "gsr_scale", 0) & 0xF
        source = _sparc_dread(cpu_state, operands[0])
        packed_src = _sparc_dread(cpu_state, operands[1])
        words = []
        for shift in (32, 0):
            value = (packed_src >> shift) & 0xFFFFFFFF
            trunc = _signed((value << scale) & ((1 << (32 + scale)) - 1), 32 + scale) >> 23
            pixel = 0 if trunc < 0 else 255 if trunc > 255 else trunc
            merged = ((((source >> shift) & 0xFFFFFFFF) << 8) | pixel) & 0xFFFFFFFF
            words.append(merged)
        _sparc_dwrite(cpu_state, operands[2], (words[0] << 32) | words[1])
    ops["fpack32"] = fpack32

    def fpackfix(self, cpu_state, operands):
        scale = getattr(cpu_state, "gsr_scale", 0) & 0xF
        packed_src = _sparc_dread(cpu_state, operands[0])
        halves = []
        for shift in (32, 0):
            value = (packed_src >> shift) & 0xFFFFFFFF
            trunc = _signed((value << scale) & ((1 << (32 + scale)) - 1), 32 + scale) >> 16
            halves.append(max(-32768, min(32767, trunc)) & 0xFFFF)
        cpu_state.f[_sparc_findex(operands[1])] = (halves[0] << 16) | halves[1]
    ops["fpackfix"] = fpackfix
    return ops


def _sparc_bits(value, high, low):
    return (value >> low) & ((1 << (high - low + 1)) - 1)


def _sparc_array8(rs1, n):
    result = 0
    result |= _sparc_bits(rs1, 12, 11) << 0
    result |= _sparc_bits(rs1, 34, 33) << 2
    result |= _sparc_bits(rs1, 55, 55) << 4
    result |= _sparc_bits(rs1, 16, 13) << 5
    result |= _sparc_bits(rs1, 38, 35) << 9
    result |= _sparc_bits(rs1, 59, 56) << 13
    if n:
        result |= _sparc_bits(rs1, 17 + n - 1, 17) << 17
        result |= _sparc_bits(rs1, 39 + n - 1, 39) << (17 + n)
    result |= _sparc_bits(rs1, 63, 60) << (17 + 2 * n)
    return result


def _sparc_cmask(mnemonic, bits):
    mask = 0
    if mnemonic == "cmask8":
        for index in range(8):
            nibble = (7 - index) if (bits >> index) & 1 else (0xF - index)
            mask |= nibble << (4 * index)
        return mask
    if mnemonic == "cmask16":
        table = ((0xEF, 0x67), (0xCD, 0x45), (0xAB, 0x23), (0x89, 0x01))
        for index, (zero, one) in enumerate(table):
            mask |= (one if (bits >> index) & 1 else zero) << (8 * index)
        return mask
    table = ((0xCDEF, 0x4567), (0x89AB, 0x0123))
    for index, (zero, one) in enumerate(table):
        mask |= (one if (bits >> index) & 1 else zero) << (16 * index)
    return mask


def _vis_single_part(cpu_state, operands, width, fn):
    count = 32 // width
    left = _lanes(cpu_state.f[_sparc_findex(operands[0])], width, count)
    right = _lanes(cpu_state.f[_sparc_findex(operands[1])], width, count)
    cpu_state.f[_sparc_findex(operands[2])] = _pack_lanes([fn(a, b) for a, b in zip(left, right)], width)


def _edge_mask(left, right, size, little):
    # TABLE A-4 / A-5 of the UltraSPARC VIS description, 32-bit addressing.
    low_left, low_right = left & 7, right & 7
    if size == 8:
        table = (
            [(0xFF, 0x80), (0x7F, 0xC0), (0x3F, 0xE0), (0x1F, 0xF0),
             (0x0F, 0xF8), (0x07, 0xFC), (0x03, 0xFE), (0x01, 0xFF)]
            if not little else
            [(0xFF, 0x01), (0xFE, 0x03), (0xFC, 0x07), (0xF8, 0x0F),
             (0xF0, 0x1F), (0xE0, 0x3F), (0xC0, 0x7F), (0x80, 0xFF)]
        )
        left_mask, right_mask = table[low_left][0], table[low_right][1]
    elif size == 16:
        table = (
            [(0xF, 0x8), (0xF, 0x8), (0x7, 0xC), (0x7, 0xC),
             (0x3, 0xE), (0x3, 0xE), (0x1, 0xF), (0x1, 0xF)]
            if not little else
            [(0xF, 0x1), (0xF, 0x1), (0xE, 0x3), (0xE, 0x3),
             (0xC, 0x7), (0xC, 0x7), (0x8, 0xF), (0x8, 0xF)]
        )
        left_mask, right_mask = table[low_left][0], table[low_right][1]
    else:
        table = (
            [(0x3, 0x2), (0x3, 0x2), (0x3, 0x2), (0x3, 0x2),
             (0x1, 0x3), (0x1, 0x3), (0x1, 0x3), (0x1, 0x3)]
            if not little else
            [(0x3, 0x1), (0x3, 0x1), (0x3, 0x1), (0x3, 0x1),
             (0x2, 0x3), (0x2, 0x3), (0x2, 0x3), (0x2, 0x3)]
        )
        left_mask, right_mask = table[low_left][0], table[low_right][1]
    if (left & ~7) == (right & ~7):
        return left_mask & right_mask
    return left_mask


VIS_OPS = _build_vis()


# --------------------------------------------------------------------------
# Xtensa
# --------------------------------------------------------------------------

def xtensa_step(self, cpu_state, program, labels, index):
    text = program[index]
    mnemonic, _, rest = text.partition(" ")
    mnemonic = mnemonic.lower()
    wide = mnemonic[:-2] if mnemonic.endswith(".n") else mnemonic
    ops = cpu.split_operands(rest) if rest else []
    nxt = index + 1
    handled = xtensa_more(self, cpu_state, wide, mnemonic, ops, labels, nxt)
    if handled is None:
        nxt = XTENSA_STEP(self, cpu_state, program, labels, index)
    else:
        nxt = handled
    lend = getattr(cpu_state, "lend", None)
    if lend is not None and nxt == lend and getattr(cpu_state, "lcount", 0):
        cpu_state.lcount -= 1
        return cpu_state.lbeg
    return nxt


def _half(value, high):
    return _signed((value >> 16) if high else (value & 0xFFFF), 16)


def xtensa_more(self, cpu_state, wide, mnemonic, ops, labels, nxt):
    if wide in ("add.s", "sub.s", "mul.s", "abs.s", "neg.s", "mov.s"):
        return None
    if wide == "const.s":
        table = {0: 0x00000000, 1: 0x3F800000, 2: 0x40000000, 3: 0x3F000000}
        cpu_state.f[int(ops[0][1:])] = table[cpu.immediate(ops[1])]
        return nxt
    if wide in ("div0.s", "recip0.s", "sqrt0.s", "rsqrt0.s"):
        source = cpu_state.f[int(ops[1][1:])]
        if wide in ("div0.s", "sqrt0.s"):
            source = _xtensa_nexp01(source) ^ 0x80000000
        if wide in ("div0.s", "recip0.s"):
            cpu_state.f[int(ops[0][1:])] = _xtensa_recip_seed(source)
        else:
            cpu_state.f[int(ops[0][1:])] = _xtensa_rsqrt_seed(source)
        return nxt
    if wide == "addexp.s":
        dest, source = int(ops[0][1:]), int(ops[1][1:])
        left, right = cpu_state.f[dest], cpu_state.f[source]
        sign = ((left >> 31) ^ (right >> 31)) & 1
        exponent = (((left >> 23) & 0xFF) + ((right >> 23) & 0xFF) - 127) & 0xFF
        cpu_state.f[dest] = (sign << 31) | (exponent << 23) | (left & 0x7FFFFF)
        return nxt
    if wide == "addexpm.s":
        dest, source = int(ops[0][1:]), int(ops[1][1:])
        left, right = cpu_state.f[dest], cpu_state.f[source]
        sign = ((left >> 31) ^ ((right >> 22) & 1)) & 1
        exponent = (((left >> 23) & 0xFF) + ((right >> 14) & 0xFF) - 127) & 0xFF
        cpu_state.f[dest] = (sign << 31) | (exponent << 23) | (left & 0x7FFFFF)
        return nxt
    if wide == "nexp01.s":
        source = cpu_state.f[int(ops[1][1:])]
        cpu_state.f[int(ops[0][1:])] = _xtensa_nexp01(source)
        return nxt
    if wide in ("l32e", "s32e"):
        address = (cpu_state.a[self.reg(ops[1])] + cpu.immediate(ops[2])) & 0xFFFFFFFF
        if wide == "l32e":
            cpu_state.a[self.reg(ops[0])] = cpu_state.memory.read(address, 4)
        else:
            cpu_state.memory.write(address, 4, cpu_state.a[self.reg(ops[0])])
        return nxt
    if wide == "rotw":
        count = cpu.immediate(ops[0])
        if count >= 8:
            count -= 16
        _xtensa_rotate(cpu_state, count * 4)
        return nxt
    if wide == "set_bit_gpio_out":
        cpu_state.gpio_out = (getattr(cpu_state, "gpio_out", 0) | (cpu.immediate(ops[0]) & 0xFF)) & 0xFF
        return nxt
    if wide == "clr_bit_gpio_out":
        cpu_state.gpio_out = (getattr(cpu_state, "gpio_out", 0) & ~(cpu.immediate(ops[0]) & 0xFF)) & 0xFF
        return nxt
    if wide == "wr_mask_gpio_out":
        value = cpu_state.a[self.reg(ops[0])] & 0xFF
        mask = cpu_state.a[self.reg(ops[1])] & 0xFF
        current = getattr(cpu_state, "gpio_out", 0)
        cpu_state.gpio_out = ((current & ~mask) | (value & mask)) & 0xFF
        return nxt
    if wide == "get_gpio_in":
        cpu_state.a[self.reg(ops[0])] = getattr(cpu_state, "gpio_in", 0) & 0xFF
        return nxt
    if wide in ("wur.fcr", "wur.fsr", "rur.fcr", "rur.fsr"):
        name = "fcr" if wide.endswith("fcr") else "fsr"
        if wide.startswith("wur"):
            setattr(cpu_state, name, cpu_state.a[self.reg(ops[0])] & 0xFFFFFFFF)
        else:
            cpu_state.a[self.reg(ops[0])] = getattr(cpu_state, name, 0)
        return nxt
    if wide in ("madd.s", "msub.s", "maddn.s"):
        dest = int(ops[0][1:])
        left = _f32(cpu_state.f[int(ops[1][1:])], "<")
        right = _f32(cpu_state.f[int(ops[2][1:])], "<")
        current = _f32(cpu_state.f[dest], "<")
        result = current + left * right if wide != "msub.s" else current - left * right
        cpu_state.f[dest] = _p32(result, "<")
        return nxt
    if wide in ("lsi", "lsip", "lsx", "lsxp"):
        dest = int(ops[0][1:])
        base = self.reg(ops[1])
        offset = cpu.immediate(ops[2]) if wide in ("lsi", "lsip") else cpu_state.a[self.reg(ops[2])]
        address = (cpu_state.a[base] + offset) & 0xFFFFFFFF
        cpu_state.f[dest] = cpu_state.memory.read(address, 4)
        if wide in ("lsip", "lsxp"):
            cpu_state.a[base] = (cpu_state.a[base] + (offset if wide == "lsip" else 4)) & 0xFFFFFFFF
        return nxt
    if wide in ("ssi", "ssip", "ssx", "ssxp"):
        source = int(ops[0][1:])
        base = self.reg(ops[1])
        offset = cpu.immediate(ops[2]) if wide in ("ssi", "ssip") else cpu_state.a[self.reg(ops[2])]
        address = (cpu_state.a[base] + offset) & 0xFFFFFFFF
        cpu_state.memory.write(address, 4, cpu_state.f[source])
        if wide in ("ssip", "ssxp"):
            cpu_state.a[base] = (cpu_state.a[base] + (offset if wide == "ssip" else 4)) & 0xFFFFFFFF
        return nxt
    if wide in ("float.s", "ufloat.s"):
        dest = int(ops[0][1:])
        raw = cpu_state.a[self.reg(ops[1])]
        number = raw if wide.startswith("u") else self.signed(raw)
        scale = cpu.immediate(ops[2])
        cpu_state.f[dest] = _p32(number / float(1 << scale), "<")
        return nxt
    if wide in ("trunc.s", "utrunc.s", "round.s", "floor.s", "ceil.s"):
        number = _f32(cpu_state.f[int(ops[1][1:])], "<")
        scale = cpu.immediate(ops[2]) if len(ops) > 2 else 0
        scaled = number * float(1 << scale)
        if wide == "floor.s":
            integer = math.floor(scaled)
        elif wide == "ceil.s":
            integer = math.ceil(scaled)
        elif wide == "round.s":
            integer = int(round(scaled))
        else:
            integer = int(scaled)
        cpu_state.a[self.reg(ops[0])] = integer & 0xFFFFFFFF
        return nxt
    if wide in ("oeq.s", "olt.s", "ole.s", "ueq.s", "ult.s", "ule.s", "un.s"):
        left = _f32(cpu_state.f[int(ops[1][1:])], "<")
        right = _f32(cpu_state.f[int(ops[2][1:])], "<")
        unordered = math.isnan(left) or math.isnan(right)
        result = {
            "oeq.s": (not unordered) and left == right,
            "olt.s": (not unordered) and left < right,
            "ole.s": (not unordered) and left <= right,
            "ueq.s": unordered or left == right,
            "ult.s": unordered or left < right,
            "ule.s": unordered or left <= right,
            "un.s": unordered,
        }[wide]
        cpu_state.b[int(ops[0][1:])] = 1 if result else 0
        return nxt
    if wide in ("rfr", "wfr"):
        if wide == "rfr":
            cpu_state.a[self.reg(ops[0])] = cpu_state.f[int(ops[1][1:])]
        else:
            cpu_state.f[int(ops[0][1:])] = cpu_state.a[self.reg(ops[1])]
        return nxt
    if wide in ("andb", "andbc", "orb", "orbc", "xorb"):
        left = cpu_state.b[int(ops[1][1:])]
        right = cpu_state.b[int(ops[2][1:])]
        if wide == "andbc":
            right ^= 1
        if wide == "orbc":
            right ^= 1
        cpu_state.b[int(ops[0][1:])] = {
            "andb": left & right, "andbc": left & right, "orb": left | right,
            "orbc": left | right, "xorb": left ^ right,
        }[wide]
        return nxt
    if wide in ("all4", "any4", "all8", "any8"):
        start = int(ops[1][1:])
        count = 4 if wide.endswith("4") else 8
        bits = cpu_state.b[start:start + count]
        cpu_state.b[int(ops[0][1:])] = int(all(bits) if wide.startswith("all") else any(bits))
        return nxt
    if wide in ("bf", "bt"):
        taken = cpu_state.b[int(ops[0][1:])] == (0 if wide == "bf" else 1)
        return self.target(labels, ops[1]) if taken else nxt
    if wide in ("movf", "movt"):
        if cpu_state.b[int(ops[2][1:])] == (0 if wide == "movf" else 1):
            cpu_state.a[self.reg(ops[0])] = cpu_state.a[self.reg(ops[1])]
        return nxt
    if wide in ("movf.s", "movt.s", "moveqz.s", "movnez.s", "movltz.s", "movgez.s"):
        dest, source = int(ops[0][1:]), int(ops[1][1:])
        if wide.endswith(".s") and wide.startswith("mov") and wide[3] in "ft":
            take = cpu_state.b[int(ops[2][1:])] == (0 if wide.startswith("movf") else 1)
        else:
            test = cpu_state.a[self.reg(ops[2])]
            take = {"moveqz.s": test == 0, "movnez.s": test != 0,
                    "movltz.s": self.signed(test) < 0, "movgez.s": self.signed(test) >= 0}[wide]
        if take:
            cpu_state.f[dest] = cpu_state.f[source]
        return nxt
    if wide == "clamps":
        bits = cpu.immediate(ops[2])
        value = self.signed(cpu_state.a[self.reg(ops[1])])
        low, high = -(1 << bits), (1 << bits) - 1
        cpu_state.a[self.reg(ops[0])] = max(low, min(high, value)) & 0xFFFFFFFF
        return nxt
    if wide == "s32c1i":
        address = (cpu_state.a[self.reg(ops[1])] + cpu.immediate(ops[2])) & 0xFFFFFFFF
        old = cpu_state.memory.read(address, 4)
        if old == getattr(cpu_state, "scompare1", 0):
            cpu_state.memory.write(address, 4, cpu_state.a[self.reg(ops[0])])
        cpu_state.a[self.reg(ops[0])] = old
        return nxt
    if wide in ("loop", "loopgtz", "loopnez"):
        count = cpu_state.a[self.reg(ops[0])]
        take = wide == "loop" or (wide == "loopgtz" and self.signed(count) > 0) or (wide == "loopnez" and count != 0)
        if not take:
            return self.target(labels, ops[1])
        cpu_state.lcount = (count - 1) & 0xFFFFFFFF
        cpu_state.lbeg = nxt
        cpu_state.lend = self.target(labels, ops[1])
        return nxt
    if wide in ("call4", "call8", "call12", "callx4", "callx8", "callx12"):
        increment = {"call4": 1, "call8": 2, "call12": 3, "callx4": 1, "callx8": 2, "callx12": 3}[wide]
        cpu_state.callinc = increment
        link = increment * 4
        cpu_state.a[link] = (increment << 30) | nxt
        if wide.startswith("callx"):
            target = cpu_state.a[self.reg(ops[0])]
            if target not in labels and ops[0] not in labels:
                # The example names the callee with a label held in the register as an index.
                return target
            return labels.get(ops[0], target)
        return self.target(labels, ops[0])
    if wide == "entry":
        increment = getattr(cpu_state, "callinc", 1)
        frame = cpu.immediate(ops[1])
        stack = self.reg(ops[0])
        pointer = (cpu_state.a[stack] - frame) & 0xFFFFFFFF
        _xtensa_rotate(cpu_state, increment * 4)
        cpu_state.a[stack] = pointer
        return nxt
    if wide in ("retw",):
        increment = cpu_state.a[0] >> 30
        target = cpu_state.a[0] & 0x3FFFFFFF
        _xtensa_rotate(cpu_state, -(increment * 4))
        return target
    if wide == "jx":
        return cpu_state.a[self.reg(ops[0])]
    if wide == "callx0":
        cpu_state.a[0] = nxt
        return cpu_state.a[self.reg(ops[0])]
    if wide in ("ldinc", "lddec"):
        mac = ops[0].lower()
        address_reg = self.reg(ops[1])
        if wide == "ldinc":
            cpu_state.a[address_reg] = (cpu_state.a[address_reg] + 4) & 0xFFFFFFFF
            address = cpu_state.a[address_reg]
        else:
            cpu_state.a[address_reg] = (cpu_state.a[address_reg] - 4) & 0xFFFFFFFF
            address = cpu_state.a[address_reg]
        cpu_state.m[int(mac[1:])] = cpu_state.memory.read(address, 4)
        return nxt
    mac = re.fullmatch(r"(u?mul|mula|muls)\.(aa|ad|da|dd)\.(ll|lh|hl|hh)(?:\.(ldinc|lddec))?", wide)
    if mac:
        return _xtensa_mac(self, cpu_state, mac, ops, nxt)
    if wide in ("wsr", "rsr", "xsr", "wur", "rur"):
        return _xtensa_special(self, cpu_state, wide, ops, nxt)
    if wide in ("memw", "extw", "dsync", "esync", "isync", "rsync", "excw", "nop"):
        return nxt if wide != "nop" else None
    if wide == "rsil":
        # ISA Summary 8.3.273: AR[t] ← PS, then PS.INTLEVEL ← imm.
        cpu_state.a[self.reg(ops[0])] = getattr(cpu_state, "ps", 0) & 0xFFFFFFFF
        cpu_state.ps = (getattr(cpu_state, "ps", 0) & ~0xF) | (cpu.immediate(ops[1]) & 0xF)
        return nxt
    if wide in ("movsp",):
        cpu_state.a[self.reg(ops[0])] = cpu_state.a[self.reg(ops[1])]
        return nxt
    return None


def _xtensa_nexp01(bits):
    sign = (bits >> 31) & 1
    exponent = (bits >> 23) & 0xFF
    mantissa = bits & 0x7FFFFF
    inverted = sign ^ 1
    if exponent == 0x18:
        return (inverted << 31) | (0x17 << 23) | mantissa
    if (bits & 0x7FFFFFFF) == 0:
        return (inverted << 31) | (1 << 30)
    value = abs(_f32(bits, "<"))
    if value == 0.0 or math.isnan(value) or math.isinf(value):
        return (inverted << 31) | (exponent << 23) | mantissa
    if exponent == 0:
        while value < 1.0:
            value *= 2.0
    power = math.floor(math.log2(value) / 2.0)
    return _p32(-(value / (4.0 ** power)) if sign == 0 else (value / (4.0 ** power)), "<") ^ (0 if sign == 0 else 0x80000000)


def _xtensa_rotate(cpu_state, delta):
    phys = getattr(cpu_state, "phys", None)
    if phys is None:
        cpu_state.phys = [0] * 64
        cpu_state.base = 0
        phys = cpu_state.phys
    base = getattr(cpu_state, "base", 0)
    for index in range(16):
        phys[(base + index) % 64] = cpu_state.a[index]
    base = (base + delta) % 64
    cpu_state.base = base
    for index in range(16):
        cpu_state.a[index] = phys[(base + index) % 64]


def _xtensa_mac(self, cpu_state, match, ops, nxt):
    kind, pair, halves, update = match.groups()
    high_s, high_t = halves[0] == "h", halves[1] == "h"
    unsigned = kind == "umul"
    if pair == "aa":
        left = cpu_state.a[self.reg(ops[0])]
        right = cpu_state.a[self.reg(ops[1])]
    elif pair == "ad":
        left = cpu_state.a[self.reg(ops[0])]
        right = cpu_state.m[int(ops[1][1:])]
    elif pair == "da":
        left = cpu_state.m[int(ops[0][1:])]
        right = cpu_state.a[self.reg(ops[1])]
    else:
        left = cpu_state.m[int(ops[0][1:])]
        right = cpu_state.m[int(ops[1][1:])]
    a = (left >> 16) & 0xFFFF if high_s else left & 0xFFFF
    b = (right >> 16) & 0xFFFF if high_t else right & 0xFFFF
    if not unsigned:
        a, b = _signed(a, 16), _signed(b, 16)
    product = a * b
    if kind == "mula":
        cpu_state.acc = (cpu_state.acc + product) & ((1 << 40) - 1)
    elif kind == "muls":
        cpu_state.acc = (cpu_state.acc - product) & ((1 << 40) - 1)
    else:
        cpu_state.acc = product & ((1 << 40) - 1)
    if update:
        # The combined form also names the address register and the MAC register.
        address_reg = self.reg(ops[2])
        mac = int(ops[3][1:])
        if update == "ldinc":
            cpu_state.a[address_reg] = (cpu_state.a[address_reg] + 4) & 0xFFFFFFFF
        else:
            cpu_state.a[address_reg] = (cpu_state.a[address_reg] - 4) & 0xFFFFFFFF
        cpu_state.m[mac] = cpu_state.memory.read(cpu_state.a[address_reg], 4)
    return nxt


def _xtensa_special(self, cpu_state, wide, ops, nxt):
    if wide in ("rsr", "wsr", "xsr"):
        # Listing order is `rsr at, sr`, `wsr at, sr` and `xsr at, sr`.
        reg = ops[0]
        name = ops[1].lower()
        current = (cpu_state.sar if name == "sar"
                   else getattr(cpu_state, "scompare1", 0) if name == "scompare1"
                   else getattr(cpu_state, "ps", 0) if name == "ps"
                   else 0)
        if wide == "rsr":
            cpu_state.a[self.reg(reg)] = current
        elif wide == "wsr":
            value = cpu_state.a[self.reg(ops[0])]
            if name == "sar":
                cpu_state.sar = value & 63
            elif name == "scompare1":
                cpu_state.scompare1 = value
            elif name == "ps":
                cpu_state.ps = value & 0xFFFFFFFF
        else:
            value = cpu_state.a[self.reg(reg)]
            cpu_state.a[self.reg(reg)] = current
            if name == "sar":
                cpu_state.sar = value & 63
            elif name == "ps":
                cpu_state.ps = value & 0xFFFFFFFF
        return nxt
    # User registers: 0 is the low half of the MAC accumulator in these examples.
    if wide == "rur":
        cpu_state.a[self.reg(ops[0])] = cpu_state.acc & 0xFFFFFFFF
    else:
        cpu_state.acc = cpu_state.a[self.reg(ops[0])]
    return nxt


# AVR DES (XMEGA): IP and inverse IP each round, key in R8-R15, LSB in R0/R8.
_DES_IP = (
    58, 50, 42, 34, 26, 18, 10, 2, 60, 52, 44, 36, 28, 20, 12, 4,
    62, 54, 46, 38, 30, 22, 14, 6, 64, 56, 48, 40, 32, 24, 16, 8,
    57, 49, 41, 33, 25, 17, 9, 1, 59, 51, 43, 35, 27, 19, 11, 3,
    61, 53, 45, 37, 29, 21, 13, 5, 63, 55, 47, 39, 31, 23, 15, 7)
_DES_FP = (
    40, 8, 48, 16, 56, 24, 64, 32, 39, 7, 47, 15, 55, 23, 63, 31,
    38, 6, 46, 14, 54, 22, 62, 30, 37, 5, 45, 13, 53, 21, 61, 29,
    36, 4, 44, 12, 52, 20, 60, 28, 35, 3, 43, 11, 51, 19, 59, 27,
    34, 2, 42, 10, 50, 18, 58, 26, 33, 1, 41, 9, 49, 17, 57, 25)
_DES_E = (
    32, 1, 2, 3, 4, 5, 4, 5, 6, 7, 8, 9, 8, 9, 10, 11, 12, 13, 12, 13, 14, 15, 16, 17,
    16, 17, 18, 19, 20, 21, 20, 21, 22, 23, 24, 25, 24, 25, 26, 27, 28, 29, 28, 29, 30, 31, 32, 1)
_DES_P = (
    16, 7, 20, 21, 29, 12, 28, 17, 1, 15, 23, 26, 5, 18, 31, 10,
    2, 8, 24, 14, 32, 27, 3, 9, 19, 13, 30, 6, 22, 11, 4, 25)
_DES_PC1 = (
    57, 49, 41, 33, 25, 17, 9, 1, 58, 50, 42, 34, 26, 18, 10, 2,
    59, 51, 43, 35, 27, 19, 11, 3, 60, 52, 44, 36, 63, 55, 47, 39,
    31, 23, 15, 7, 62, 54, 46, 38, 30, 22, 14, 6, 61, 53, 45, 37,
    29, 21, 13, 5, 28, 20, 12, 4)
_DES_PC2 = (
    14, 17, 11, 24, 1, 5, 3, 28, 15, 6, 21, 10, 23, 19, 12, 4,
    26, 8, 16, 7, 27, 20, 13, 2, 41, 52, 31, 37, 47, 55, 30, 40,
    51, 45, 33, 48, 44, 49, 39, 56, 34, 53, 46, 42, 50, 36, 29, 32)
_DES_SHIFTS = (1, 1, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 1)
_DES_SBOX = (
    (14, 4, 13, 1, 2, 15, 11, 8, 3, 10, 6, 12, 5, 9, 0, 7, 0, 15, 7, 4, 14, 2, 13, 1, 10, 6, 12, 11, 9, 5, 3, 8, 4, 1, 14, 8, 13, 6, 2, 11, 15, 12, 9, 7, 3, 10, 5, 0, 15, 12, 8, 2, 4, 9, 1, 7, 5, 11, 3, 14, 10, 0, 6, 13),
    (15, 1, 8, 14, 6, 11, 3, 4, 9, 7, 2, 13, 12, 0, 5, 10, 3, 13, 4, 7, 15, 2, 8, 14, 12, 0, 1, 10, 6, 9, 11, 5, 0, 14, 7, 11, 10, 4, 13, 1, 5, 8, 12, 6, 9, 3, 2, 15, 13, 8, 10, 1, 3, 15, 4, 2, 11, 6, 7, 12, 0, 5, 14, 9),
    (10, 0, 9, 14, 6, 3, 15, 5, 1, 13, 12, 7, 11, 4, 2, 8, 13, 7, 0, 9, 3, 4, 6, 10, 2, 8, 5, 14, 12, 11, 15, 1, 13, 6, 4, 9, 8, 15, 3, 0, 11, 1, 2, 12, 5, 10, 14, 7, 1, 10, 13, 0, 6, 9, 8, 7, 4, 15, 14, 3, 11, 5, 2, 12),
    (7, 13, 14, 3, 0, 6, 9, 10, 1, 2, 8, 5, 11, 12, 4, 15, 13, 8, 11, 5, 6, 15, 0, 3, 4, 7, 2, 12, 1, 10, 14, 9, 10, 6, 9, 0, 12, 11, 7, 13, 15, 1, 3, 14, 5, 2, 8, 4, 3, 15, 0, 6, 10, 1, 13, 8, 9, 4, 5, 11, 12, 7, 2, 14),
    (2, 12, 4, 1, 7, 10, 11, 6, 8, 5, 3, 15, 13, 0, 14, 9, 14, 11, 2, 12, 4, 7, 13, 1, 5, 0, 15, 10, 3, 9, 8, 6, 4, 2, 1, 11, 10, 13, 7, 8, 15, 9, 12, 5, 6, 3, 0, 14, 11, 8, 12, 7, 1, 14, 2, 13, 6, 15, 0, 9, 10, 4, 5, 3),
    (12, 1, 10, 15, 9, 2, 6, 8, 0, 13, 3, 4, 14, 7, 5, 11, 10, 15, 4, 2, 7, 12, 9, 5, 6, 1, 13, 14, 0, 11, 3, 8, 9, 14, 15, 5, 2, 8, 12, 3, 7, 0, 4, 10, 1, 13, 11, 6, 4, 3, 2, 12, 9, 5, 15, 10, 11, 14, 1, 7, 6, 0, 8, 13),
    (4, 11, 2, 14, 15, 0, 8, 13, 3, 12, 9, 7, 5, 10, 6, 1, 13, 0, 11, 7, 4, 9, 1, 10, 14, 3, 5, 12, 2, 15, 8, 6, 1, 4, 11, 13, 12, 3, 7, 14, 10, 15, 6, 8, 0, 5, 9, 2, 6, 11, 13, 8, 1, 4, 10, 7, 9, 5, 0, 15, 14, 2, 3, 12),
    (13, 2, 8, 4, 6, 15, 11, 1, 10, 9, 3, 14, 5, 0, 12, 7, 1, 15, 13, 8, 10, 3, 7, 4, 12, 5, 6, 11, 0, 14, 9, 2, 7, 11, 4, 1, 9, 12, 14, 2, 0, 6, 10, 13, 15, 3, 5, 8, 2, 1, 14, 7, 4, 10, 8, 13, 15, 12, 9, 0, 3, 5, 6, 11),
)


def _des_perm(value, table, width):
    result = 0
    for source in table:
        result = (result << 1) | ((value >> (width - source)) & 1)
    return result


def _des_rot28(value, count):
    value &= 0x0FFFFFFF
    return ((value << count) | (value >> (28 - count))) & 0x0FFFFFFF


def _des_feistel(right, subkey):
    mixed = _des_perm(right, _DES_E, 32) ^ subkey
    packed = 0
    for index in range(8):
        chunk = (mixed >> (42 - 6 * index)) & 0x3F
        row = ((chunk >> 5) << 1) | (chunk & 1)
        col = (chunk >> 1) & 0xF
        packed = (packed << 4) | _DES_SBOX[index][row * 16 + col]
    return _des_perm(packed, _DES_P, 32)


def _des_subkey(key, round_index, decrypt):
    packed = _des_perm(key, _DES_PC1, 64)
    left, right = (packed >> 28) & 0x0FFFFFFF, packed & 0x0FFFFFFF
    last = 15 - round_index if decrypt else round_index
    for index in range(last + 1):
        left, right = _des_rot28(left, _DES_SHIFTS[index]), _des_rot28(right, _DES_SHIFTS[index])
    return _des_perm((left << 28) | right, _DES_PC2, 56)


def _avr_regs_to_des(cpu_state, base):
    # The manual places the least significant data byte in R0/R8.
    value = 0
    for offset in range(8):
        value = (value << 8) | (cpu_state.r[base + 7 - offset] & 0xFF)
    return value


def _avr_des_to_regs(cpu_state, base, value):
    for offset in range(8):
        cpu_state.r[base + offset] = (value >> (8 * offset)) & 0xFF


def _avr_des_round(cpu_state, round_index):
    data = _avr_regs_to_des(cpu_state, 0)
    key = _avr_regs_to_des(cpu_state, 8)
    block = _des_perm(data, _DES_IP, 64)
    left, right = (block >> 32) & 0xFFFFFFFF, block & 0xFFFFFFFF
    mixed = (left ^ _des_feistel(right, _des_subkey(key, round_index, cpu_state.flag("H")))) & 0xFFFFFFFF
    if round_index == 15:
        out = _des_perm((mixed << 32) | right, _DES_FP, 64)
    else:
        out = _des_perm((right << 32) | mixed, _DES_FP, 64)
    _avr_des_to_regs(cpu_state, 0, out)


_XTENSA_RECIP = (
    255, 253, 251, 249, 247, 245, 244, 242, 240, 238, 237, 235, 233, 232, 230, 228,
    227, 225, 224, 222, 221, 219, 218, 216, 215, 213, 212, 211, 209, 208, 207, 205,
    204, 203, 202, 200, 199, 198, 197, 196, 194, 193, 192, 191, 190, 189, 188, 187,
    186, 185, 184, 183, 182, 181, 180, 179, 178, 177, 176, 175, 174, 173, 172, 171,
    170, 169, 168, 168, 167, 166, 165, 164, 163, 163, 162, 161, 160, 159, 159, 158,
    157, 156, 156, 155, 154, 153, 153, 152, 151, 151, 150, 149, 149, 148, 147, 147,
    146, 145, 145, 144, 143, 143, 142, 142, 141, 140, 140, 139, 139, 138, 137, 137,
    136, 136, 135, 135, 134, 133, 133, 132, 132, 131, 131, 130, 130, 129, 129, 129)
_XTENSA_RSQRT = (
    180, 179, 178, 176, 175, 174, 172, 171, 170, 169, 168, 167, 166, 165, 163, 162,
    161, 160, 159, 158, 158, 157, 156, 155, 154, 153, 152, 151, 151, 150, 149, 148,
    147, 147, 146, 145, 144, 144, 143, 142, 142, 141, 140, 140, 139, 138, 138, 137,
    137, 136, 135, 135, 134, 134, 133, 132, 132, 131, 131, 130, 130, 129, 129, 128,
    255, 253, 251, 249, 247, 246, 244, 242, 241, 239, 237, 236, 234, 233, 231, 230,
    228, 227, 225, 224, 223, 221, 220, 219, 218, 216, 215, 214, 213, 212, 211, 210,
    208, 207, 206, 205, 204, 203, 202, 201, 200, 199, 198, 198, 197, 196, 195, 194,
    193, 192, 191, 191, 190, 189, 188, 187, 187, 186, 185, 184, 184, 183, 182, 181)


def _xtensa_norm_fields(bits):
    sign = (bits >> 31) & 1
    exponent = (bits >> 23) & 0xFF
    mantissa = bits & 0x7FFFFF
    if exponent == 0 and mantissa:
        while mantissa < 0x800000:
            mantissa <<= 1
            exponent -= 1
        mantissa &= 0x7FFFFF
        exponent += 1
    return sign, exponent, mantissa


def _xtensa_recip_seed(bits):
    sign, exponent, mantissa = _xtensa_norm_fields(bits)
    if exponent == 0xFF:
        if mantissa:
            return bits | 0x400000
        return (sign << 31)
    if exponent == 0 and mantissa == 0:
        return (sign << 31) | 0x7F800000
    table = _XTENSA_RECIP[(mantissa >> 16) & 0x7F]
    return (sign << 31) | (((253 - exponent) & 0xFF) << 23) | ((table & 0x7F) << 16)


def _xtensa_rsqrt_seed(bits):
    sign, exponent, mantissa = _xtensa_norm_fields(bits)
    if sign:
        return 0xFFC00000
    if exponent == 0xFF:
        return bits if mantissa else 0
    if exponent == 0 and mantissa == 0:
        return 0x7F800000
    table = _XTENSA_RSQRT[((exponent & 1) << 6) | ((mantissa >> 17) & 0x3F)]
    return (((380 - exponent) >> 1) << 23) | ((table & 0x7F) << 16)


def _sparc_qread(cpu_state, name):
    index = _sparc_findex(name)
    value = 0
    for offset in range(4):
        value = (value << 32) | (cpu_state.f[index + offset] & 0xFFFFFFFF)
    return value


def _sparc_qwrite(cpu_state, name, value):
    index = _sparc_findex(name)
    for offset in range(4):
        cpu_state.f[index + offset] = (value >> (96 - 32 * offset)) & 0xFFFFFFFF


def _sparc_q_from_bits(bits):
    sign = -1 if bits >> 127 else 1
    exponent = (bits >> 112) & 0x7FFF
    fraction = bits & ((1 << 112) - 1)
    if exponent == 0x7FFF:
        return None
    if exponent == 0:
        if fraction == 0:
            return Fraction(0)
        return sign * Fraction(fraction, 1 << 112) / (1 << 16382)
    return sign * Fraction((1 << 112) + fraction, 1 << 112) * (Fraction(2) ** (exponent - 16383))


def _sparc_q_to_bits(value):
    if value == 0:
        return 0
    sign = 1 if value < 0 else 0
    value = abs(Fraction(value))
    exponent = 0
    while value >= 2:
        value /= 2
        exponent += 1
    while value < 1:
        value *= 2
        exponent -= 1
    scaled = value * (1 << 112)
    whole = scaled.numerator // scaled.denominator
    remainder = scaled - whole
    if remainder > Fraction(1, 2) or (remainder == Fraction(1, 2) and whole & 1):
        whole += 1
    if whole == (1 << 113):
        whole >>= 1
        exponent += 1
    biased = exponent + 16383
    if biased >= 0x7FFF:
        return (sign << 127) | (0x7FFF << 112)
    if biased <= 0:
        return sign << 127
    return (sign << 127) | (biased << 112) | (whole & ((1 << 112) - 1))


def _sparc_d_from_bits(bits):
    return Fraction(_f64(bits))


def _sparc_s_from_bits(bits):
    return Fraction(_f32(bits, ">"))


_SPARC_CB = {
    "cbn": set(), "cb123": {1, 2, 3}, "cb12": {1, 2}, "cb13": {1, 3}, "cb1": {1},
    "cb23": {2, 3}, "cb2": {2}, "cb3": {3}, "cba": {0, 1, 2, 3}, "cb0": {0},
    "cb03": {0, 3}, "cb02": {0, 2}, "cb023": {0, 2, 3}, "cb01": {0, 1},
    "cb013": {0, 1, 3}, "cb012": {0, 1, 2},
}


def _sparc_fcc_ops(ops):
    if ops and ops[0].lower().lstrip("%").startswith("fcc"):
        return ops[1], ops[2]
    return ops[0], ops[1]


def _sparc_gsr(state):
    return ((getattr(state, "gsr_mask", 0) & 0xFFFFFFFF) << 32) | (
        (getattr(state, "gsr_im", 0) & 1) << 27) | (
        (getattr(state, "gsr_irnd", 0) & 3) << 25) | (
        (getattr(state, "gsr_scale", 0) & 0x1F) << 3) | (getattr(state, "gsr_align", 0) & 7)


def _sparc_set_gsr(state, value):
    state.gsr_align = value & 7
    state.gsr_scale = (value >> 3) & 0x1F
    state.gsr_irnd = (value >> 25) & 3
    state.gsr_im = (value >> 27) & 1
    state.gsr_mask = (value >> 32) & 0xFFFFFFFF if value > 0xFFFFFFFF else value & 0xFFFFFFFF


def _sparc_rest(self, cpu_state, mnemonic, ops, program, labels, index, delay, text, annul, done):
    nxt = index + 1
    if mnemonic == "siam":
        # UltraSPARC Architecture 2005 §7.85: GSR.im ← mode{2}, GSR.irnd ← mode{1:0}.
        mode = cpu.immediate(ops[0]) & 7
        cpu_state.gsr_im = (mode >> 2) & 1
        cpu_state.gsr_irnd = mode & 3
        return done()
    if mnemonic in _SPARC_CB:
        taken = getattr(cpu_state, "ccc", 0) in _SPARC_CB[mnemonic]
        if mnemonic == "cba":
            taken = True
        if mnemonic == "cbn":
            taken = False
        target = self.target(labels, ops[0])
        if not delay:
            return target if taken else nxt
        return self.delayed(cpu_state, program, labels, nxt, target if taken else nxt, annul, taken)
    if mnemonic in ("rd", "wr", "wrpr", "pwr"):
        if mnemonic == "rd":
            source = ops[0].lower().lstrip("%")
            value = {
                "y": cpu_state.y,
                "gsr": _sparc_gsr(cpu_state),
                "asr18": getattr(cpu_state, "asr18", 0),
                "psr": getattr(cpu_state, "psr", 0),
                "pstate": getattr(cpu_state, "pstate", 0),
            }.get(source)
            if value is None:
                return None
            self.write_reg(cpu_state, ops[1], value)
            return done()
        dest = ops[2].lower().lstrip("%")
        value = self.operand(cpu_state, ops[0]) ^ self.operand(cpu_state, ops[1])
        if dest == "y":
            cpu_state.y = value & 0xFFFFFFFF
        elif dest == "gsr":
            _sparc_set_gsr(cpu_state, value)
        elif dest == "asr18":
            cpu_state.asr18 = value & 0xFFFFFFFF
        elif dest in ("psr", "pstate"):
            setattr(cpu_state, dest, value & 0xFFFFFFFF)
        else:
            return None
        return done()
    if mnemonic in ("flcmps", "flcmpd", "fcmpq", "fcmpeq"):
        left_name, right_name = _sparc_fcc_ops(ops)
        if mnemonic.endswith("q"):
            left, right = _sparc_q_from_bits(_sparc_qread(cpu_state, left_name)), _sparc_q_from_bits(
                _sparc_qread(cpu_state, right_name))
        elif mnemonic.endswith("d"):
            left = _sparc_d_from_bits(_sparc_dread(cpu_state, left_name))
            right = _sparc_d_from_bits(_sparc_dread(cpu_state, right_name))
        else:
            left = _sparc_s_from_bits(cpu_state.f[_sparc_findex(left_name)])
            right = _sparc_s_from_bits(cpu_state.f[_sparc_findex(right_name)])
        if left is None or right is None:
            cpu_state.fcc = 3
        elif left == right:
            cpu_state.fcc = 0
        elif left < right:
            cpu_state.fcc = 1
        else:
            cpu_state.fcc = 2
        return done()
    if mnemonic in ("faddq", "fsubq", "fmulq", "fdivq", "fsqrtq", "fdmulq"):
        if mnemonic == "fsqrtq":
            source = _sparc_q_from_bits(_sparc_qread(cpu_state, ops[0]))
            result = Fraction(math.sqrt(float(source))) if source and source > 0 else Fraction(0)
            _sparc_qwrite(cpu_state, ops[1], _sparc_q_to_bits(result))
            return done()
        if mnemonic == "fdmulq":
            left = _sparc_d_from_bits(_sparc_dread(cpu_state, ops[0]))
            right = _sparc_d_from_bits(_sparc_dread(cpu_state, ops[1]))
            _sparc_qwrite(cpu_state, ops[2], _sparc_q_to_bits(left * right))
            return done()
        left = _sparc_q_from_bits(_sparc_qread(cpu_state, ops[0]))
        right = _sparc_q_from_bits(_sparc_qread(cpu_state, ops[1]))
        result = {"faddq": left + right, "fsubq": left - right, "fmulq": left * right,
                  "fdivq": left / right}[mnemonic]
        _sparc_qwrite(cpu_state, ops[2], _sparc_q_to_bits(result))
        return done()
    if mnemonic in ("fstoq", "fdtoq", "fitoq", "fxtoq", "fqtos", "fqtod", "fqtoi", "fqtox"):
        dest = ops[1]
        if mnemonic == "fstoq":
            _sparc_qwrite(cpu_state, dest, _sparc_q_to_bits(_sparc_s_from_bits(cpu_state.f[_sparc_findex(ops[0])])))
        elif mnemonic == "fdtoq":
            _sparc_qwrite(cpu_state, dest, _sparc_q_to_bits(_sparc_d_from_bits(_sparc_dread(cpu_state, ops[0]))))
        elif mnemonic == "fitoq":
            _sparc_qwrite(cpu_state, dest, _sparc_q_to_bits(Fraction(_signed(cpu_state.f[_sparc_findex(ops[0])], 32))))
        elif mnemonic == "fxtoq":
            source = ops[0]
            if source.lower().lstrip("%").startswith("f"):
                integer = _signed(_sparc_dread(cpu_state, source), 64)
            else:
                integer = _signed(self.read_reg(cpu_state, source), 32)
            _sparc_qwrite(cpu_state, dest, _sparc_q_to_bits(Fraction(integer)))
        elif mnemonic == "fqtos":
            cpu_state.f[_sparc_findex(dest)] = _p32(float(_sparc_q_from_bits(_sparc_qread(cpu_state, ops[0]))), ">")
        elif mnemonic == "fqtod":
            _sparc_dwrite(cpu_state, dest, _p64(float(_sparc_q_from_bits(_sparc_qread(cpu_state, ops[0])))))
        elif mnemonic == "fqtoi":
            cpu_state.f[_sparc_findex(dest)] = int(_sparc_q_from_bits(_sparc_qread(cpu_state, ops[0]))) & 0xFFFFFFFF
        else:
            _sparc_dwrite(cpu_state, dest, int(_sparc_q_from_bits(_sparc_qread(cpu_state, ops[0]))) & 0xFFFFFFFFFFFFFFFF)
        return done()
    return None


def install():
    global AVR_STEP, M68K_STEP, SPARC_EXECUTE, XTENSA_STEP
    if getattr(cpu.AvrRunner, "_more", False):
        return
    AVR_STEP = cpu.AvrRunner.step
    M68K_STEP = cpu.M68kRunner.step
    SPARC_EXECUTE = cpu.SparcRunner.execute
    XTENSA_STEP = cpu.XtensaRunner.step
    cpu.AvrRunner.step = avr_step
    cpu.M68kRunner.step = m68k_step
    cpu.SparcRunner.execute = sparc_execute
    cpu.XtensaRunner.step = xtensa_step

    original_sparc_fresh = cpu.SparcRunner.fresh
    original_sparc_load = cpu.SparcRunner.load
    original_sparc_read = cpu.SparcRunner.read
    original_m68k_fresh = cpu.M68kRunner.fresh
    original_m68k_load = cpu.M68kRunner.load
    original_m68k_read = cpu.M68kRunner.read
    original_xtensa_fresh = cpu.XtensaRunner.fresh
    original_xtensa_load = cpu.XtensaRunner.load
    original_xtensa_read = cpu.XtensaRunner.read

    def sparc_fresh(self):
        state = original_sparc_fresh(self)
        state.fcc = 0
        state.gsr_align = 0
        state.gsr_mask = 0
        state.gsr_scale = 0
        state.gsr_im = 0
        state.gsr_irnd = 0
        state.asr18 = 0
        state.ccc = 0
        state.psr = 0
        state.pstate = 0
        return state

    def sparc_load(self, state, name, value):
        if name == "fcc":
            state.fcc = value
            return
        if name == "gsr":
            _sparc_set_gsr(state, value)
            return
        if name == "asr18":
            state.asr18 = value & 0xFFFFFFFF
            return
        if name in ("ccc", "psr", "pstate"):
            setattr(state, name, value & 0xFFFFFFFF)
            return
        original_sparc_load(self, state, name, value)

    def sparc_read(self, state, name):
        if name == "fcc":
            return state.fcc
        if name == "gsr":
            return _sparc_gsr(state)
        if name == "asr18":
            return getattr(state, "asr18", 0)
        if name in ("ccc", "psr", "pstate"):
            return getattr(state, name, 0)
        return original_sparc_read(self, state, name)

    def m68k_fresh(self):
        state = original_m68k_fresh(self)
        state.vbr = 0
        state.sr = 0
        return state

    def m68k_load(self, state, name, value):
        if name in ("vbr", "sr"):
            setattr(state, name, value & (0xFFFF if name == "sr" else 0xFFFFFFFF))
            if name == "sr":
                state.ccr = value & 0x1F
            return
        original_m68k_load(self, state, name, value)

    def m68k_read(self, state, name):
        if name in ("vbr", "sr"):
            if name == "sr":
                return (getattr(state, "sr", 0) & 0xFFE0) | (state.ccr & 0x1F)
            return getattr(state, name, 0)
        return original_m68k_read(self, state, name)

    def xtensa_fresh(self):
        state = original_xtensa_fresh(self)
        state.b = [0] * 16
        state.m = [0] * 4
        state.acc = 0
        state.scompare1 = 0
        state.callinc = 0
        state.lend = None
        state.lcount = 0
        state.lbeg = 0
        state.phys = [0] * 64
        state.base = 0
        state.gpio_out = 0
        state.gpio_in = 0
        state.fcr = 0
        state.fsr = 0
        state.ps = 0
        return state

    def xtensa_load(self, state, name, value):
        if re.fullmatch(r"b\d|b1[0-5]", name):
            state.b[int(name[1:])] = value & 1
            return
        if re.fullmatch(r"m[0-3]", name):
            state.m[int(name[1:])] = value & 0xFFFFFFFF
            return
        if name == "acc":
            state.acc = value
            return
        if name == "scompare1":
            state.scompare1 = value & 0xFFFFFFFF
            return
        if name in ("gpio_out", "gpio_in", "fcr", "fsr", "ps"):
            setattr(state, name, value & (0xFF if name.startswith("gpio") else 0xFFFFFFFF))
            return
        original_xtensa_load(self, state, name, value)

    def xtensa_read(self, state, name):
        if re.fullmatch(r"b\d|b1[0-5]", name):
            return state.b[int(name[1:])]
        if re.fullmatch(r"m[0-3]", name):
            return state.m[int(name[1:])]
        if name == "acc":
            return state.acc & 0xFFFFFFFF
        if name == "acch":
            return (state.acc >> 32) & 0xFF
        if name == "scompare1":
            return state.scompare1
        if name in ("gpio_out", "gpio_in", "fcr", "fsr", "ps"):
            return getattr(state, name, 0)
        return original_xtensa_read(self, state, name)

    cpu.SparcRunner.fresh = sparc_fresh
    cpu.SparcRunner.load = sparc_load
    cpu.SparcRunner.read = sparc_read
    cpu.M68kRunner.fresh = m68k_fresh
    cpu.M68kRunner.load = m68k_load
    cpu.M68kRunner.read = m68k_read
    cpu.XtensaRunner.fresh = xtensa_fresh
    cpu.XtensaRunner.load = xtensa_load
    cpu.XtensaRunner.read = xtensa_read
    cpu.AvrRunner._more = True


install()
