"""Reference evaluators for AVR, M68000, SPARC and Xtensa examples.

Unicorn on this machine does not run these families reliably: it has no AVR
or Xtensa, its M68000 model leaves C, V and Z unchanged, and a SPARC `add`
aborts the process. The evaluators below execute the assembly text of an
example against the architecture manuals and record the state the example
reports. They are the oracle `isa_help.py run` uses for these four families.
"""
from __future__ import annotations

import re
import struct

LIMIT = 4096
CODE = 0x401000


def _help():
    try:
        import isa_help as module
    except ImportError:
        from scripts import isa_help as module
    return module


def split_operands(text):
    parts, current, depth = [], [], 0
    for char in text:
        if char in "([":
            depth += 1
        elif char in ")]":
            depth -= 1
        if char == "," and depth == 0:
            parts.append("".join(current).strip())
            current = []
        else:
            current.append(char)
    tail = "".join(current).strip()
    if tail:
        parts.append(tail)
    return parts


def parse_program(asm):
    """Instructions and the index each label names. A label is its own line."""
    labels, program = {}, []
    for raw in asm.replace(";", "\n").splitlines():
        line = raw.split("!", 1)[0].strip()
        if not line:
            continue
        if line.endswith(":"):
            labels[line[:-1].strip()] = len(program)
            continue
        program.append(line)
    if not program:
        raise ValueError(f"no instruction in {asm!r}")
    return program, labels


def immediate(text):
    text = text.strip()
    if text.startswith("#"):
        text = text[1:]
    return int(text, 0)


class Memory:
    def __init__(self, endian):
        self.endian = endian
        self.bytes = {}

    def read(self, address, width):
        data = bytes(self.bytes.get(address + offset, 0) for offset in range(width))
        return int.from_bytes(data, self.endian)

    def write(self, address, width, value):
        data = (value & ((1 << (8 * width)) - 1)).to_bytes(width, self.endian)
        for offset, byte in enumerate(data):
            self.bytes[address + offset] = byte


class CpuRunner:
    family = ""
    endian = "little"
    memory_width = 8
    flags = ()

    def format_register(self, name, value):
        if name in self.flags:
            return str(value)
        return f"0x{value:x}"

    def fresh(self):
        raise NotImplementedError

    def load(self, cpu, name, value):
        raise NotImplementedError

    def read(self, cpu, name):
        raise NotImplementedError

    def step(self, cpu, program, labels, index):
        raise NotImplementedError

    def run(self, example):
        help_module = _help()
        cpu = self.fresh()
        cpu.memory = Memory(self.endian)
        for name, text in example.get("before", []):
            value = help_module.parse_value(text)
            if name.startswith("["):
                width = (len(text) - 2) // 2
                cpu.memory.write(help_module.split_memory(name), width, value)
            else:
                self.load(cpu, name, value)
        program, labels = parse_program(example["asm"])
        index, steps = 0, 0
        while 0 <= index < len(program):
            steps += 1
            if steps > LIMIT:
                raise ValueError("the example did not finish")
            index = self.step(cpu, program, labels, index)
        result = []
        for spec in example["report"]:
            name, width = help_module.parse_name(spec)
            if name.startswith("["):
                width = width or self.memory_width
                value = cpu.memory.read(help_module.split_memory(name), width)
                result.append([name, f"0x{value:0{2 * width}x}"])
            else:
                result.append([name, self.format_register(name, self.read(cpu, name))])
        return result


# --------------------------------------------------------------------------
# AVR
# --------------------------------------------------------------------------

AVR_FLAGS = ("C", "Z", "N", "V", "S", "H", "T", "I")
AVR_BRANCH = {
    "breq": ("Z", 1), "brne": ("Z", 0), "brcs": ("C", 1), "brcc": ("C", 0),
    "brlo": ("C", 1), "brsh": ("C", 0), "brmi": ("N", 1), "brpl": ("N", 0),
    "brvs": ("V", 1), "brvc": ("V", 0), "brlt": ("S", 1), "brge": ("S", 0),
    "brhs": ("H", 1), "brhc": ("H", 0), "brts": ("T", 1), "brtc": ("T", 0),
    "brie": ("I", 1), "brid": ("I", 0),
}
AVR_BIT = {
    "sec": ("C", 1), "clc": ("C", 0), "sez": ("Z", 1), "clz": ("Z", 0),
    "sen": ("N", 1), "cln": ("N", 0), "sev": ("V", 1), "clv": ("V", 0),
    "ses": ("S", 1), "cls": ("S", 0), "seh": ("H", 1), "clh": ("H", 0),
    "set": ("T", 1), "clt": ("T", 0), "sei": ("I", 1), "cli": ("I", 0),
}


class AvrCpu:
    def __init__(self):
        self.r = [0] * 32
        self.sreg = 0
        self.sp = 0
        self.skip = False

    def flag(self, name):
        return (self.sreg >> AVR_FLAGS.index(name)) & 1

    def set_flag(self, name, value):
        bit = AVR_FLAGS.index(name)
        self.sreg = (self.sreg | (1 << bit)) if value else (self.sreg & ~(1 << bit))

    def logic(self, result):
        result &= 0xFF
        self.set_flag("Z", result == 0)
        self.set_flag("N", result >> 7)
        self.set_flag("V", 0)
        self.set_flag("S", self.flag("N"))
        return result


class AvrRunner(CpuRunner):
    """Classic AVR: 32 registers, SREG, a 16-bit data space. I/O address A is
    data address A+0x20. LPM reads the same data space the loads use."""
    family = "avr"
    flags = AVR_FLAGS

    def fresh(self):
        return AvrCpu()

    def load(self, cpu, name, value):
        if name == "sp":
            cpu.sp = value & 0xFFFF
            return
        if name in AVR_FLAGS:
            cpu.set_flag(name, value)
            return
        cpu.r[self.reg(name)] = value & 0xFF

    def read(self, cpu, name):
        if name == "sp":
            return cpu.sp
        if name in AVR_FLAGS:
            return cpu.flag(name)
        return cpu.r[self.reg(name)]

    @staticmethod
    def reg(name):
        match = re.fullmatch(r"r(\d|[12]\d|3[01])", name.lower())
        if not match:
            raise ValueError(f"unknown AVR register {name!r}")
        return int(match.group(1))

    def pointer(self, cpu, text):
        text = text.strip().upper()
        post = text.endswith("+")
        pre = text.startswith("-")
        core = text.strip("+-")
        if core == "X":
            return 26, post, pre
        if core == "Y":
            return 28, post, pre
        if core == "Z":
            return 30, post, pre
        raise ValueError(f"unknown AVR pointer {text!r}")

    def pair(self, cpu, low):
        return cpu.r[low] | (cpu.r[low + 1] << 8)

    def set_pair(self, cpu, low, value):
        cpu.r[low] = value & 0xFF
        cpu.r[low + 1] = (value >> 8) & 0xFF

    def add_flags(self, cpu, left, right, carry, result):
        result8 = result & 0xFF
        cpu.set_flag("H", ((left & 0x0F) + (right & 0x0F) + carry) > 0x0F)
        cpu.set_flag("C", result > 0xFF)
        cpu.set_flag("V", (~(left ^ right) & (left ^ result8) & 0x80) != 0)
        cpu.set_flag("N", result8 >> 7)
        cpu.set_flag("Z", result8 == 0)
        cpu.set_flag("S", cpu.flag("N") ^ cpu.flag("V"))
        return result8

    def sub_flags(self, cpu, left, right, carry, result, keep_zero):
        result8 = result & 0xFF
        cpu.set_flag("H", ((~(left & 0x0F) & (right & 0x0F)) | ((right & 0x0F) & (result8 & 0x0F)) |
                           ((result8 & 0x0F) & ~(left & 0x0F))) != 0)
        cpu.set_flag("C", result < 0)
        cpu.set_flag("V", (((left ^ right) & (left ^ result8)) & 0x80) != 0)
        cpu.set_flag("N", result8 >> 7)
        zero = result8 == 0
        cpu.set_flag("Z", (cpu.flag("Z") and zero) if keep_zero else zero)
        cpu.set_flag("S", cpu.flag("N") ^ cpu.flag("V"))
        return result8

    def step(self, cpu, program, labels, index):
        if cpu.skip:
            cpu.skip = False
            return index + 1
        text = program[index]
        mnemonic, _, rest = text.partition(" ")
        mnemonic = mnemonic.lower()
        ops = split_operands(rest) if rest else []
        nxt = index + 1

        if mnemonic in AVR_BIT:
            name, value = AVR_BIT[mnemonic]
            cpu.set_flag(name, value)
            if name in ("N", "V"):
                cpu.set_flag("S", cpu.flag("N") ^ cpu.flag("V"))
            return nxt
        if mnemonic in AVR_BRANCH:
            name, want = AVR_BRANCH[mnemonic]
            if cpu.flag(name) == want:
                return self.target(labels, ops[0])
            return nxt
        if mnemonic == "nop" or mnemonic in ("sleep", "wdr", "break"):
            return nxt
        if mnemonic == "clr":
            cpu.r[self.reg(ops[0])] = cpu.logic(0)
            return nxt
        if mnemonic == "tst":
            cpu.logic(cpu.r[self.reg(ops[0])])
            return nxt
        if mnemonic == "mov":
            cpu.r[self.reg(ops[0])] = cpu.r[self.reg(ops[1])]
            return nxt
        if mnemonic == "movw":
            dst, src = self.reg(ops[0]), self.reg(ops[1])
            cpu.r[dst], cpu.r[dst + 1] = cpu.r[src], cpu.r[src + 1]
            return nxt
        if mnemonic == "ldi":
            cpu.r[self.reg(ops[0])] = immediate(ops[1]) & 0xFF
            return nxt
        if mnemonic == "swap":
            value = cpu.r[self.reg(ops[0])]
            cpu.r[self.reg(ops[0])] = ((value & 0x0F) << 4) | (value >> 4)
            return nxt
        if mnemonic in ("add", "adc"):
            dst, src = self.reg(ops[0]), self.reg(ops[1])
            carry = cpu.flag("C") if mnemonic == "adc" else 0
            cpu.r[dst] = self.add_flags(cpu, cpu.r[dst], cpu.r[src], carry, cpu.r[dst] + cpu.r[src] + carry)
            return nxt
        if mnemonic in ("sub", "sbc", "subi", "sbci", "cp", "cpc", "cpi"):
            dst = self.reg(ops[0])
            right = immediate(ops[1]) & 0xFF if mnemonic in ("subi", "sbci", "cpi") else cpu.r[self.reg(ops[1])]
            carry = cpu.flag("C") if mnemonic in ("sbc", "sbci", "cpc") else 0
            result = self.sub_flags(cpu, cpu.r[dst], right, carry, cpu.r[dst] - right - carry,
                                    mnemonic in ("sbc", "sbci", "cpc"))
            if mnemonic in ("sub", "sbc", "subi", "sbci"):
                cpu.r[dst] = result
            return nxt
        if mnemonic in ("and", "andi", "or", "ori", "eor"):
            dst = self.reg(ops[0])
            right = immediate(ops[1]) & 0xFF if mnemonic in ("andi", "ori") else cpu.r[self.reg(ops[1])]
            left = cpu.r[dst]
            result = {"and": left & right, "andi": left & right, "or": left | right,
                      "ori": left | right, "eor": left ^ right}[mnemonic]
            cpu.r[dst] = cpu.logic(result)
            return nxt
        if mnemonic == "com":
            dst = self.reg(ops[0])
            cpu.r[dst] = cpu.logic(cpu.r[dst] ^ 0xFF)
            cpu.set_flag("C", 1)
            return nxt
        if mnemonic == "neg":
            dst = self.reg(ops[0])
            left = cpu.r[dst]
            result = self.sub_flags(cpu, 0, left, 0, -left, False)
            cpu.r[dst] = result
            cpu.set_flag("H", ((result | left) & 0x08) != 0)
            cpu.set_flag("C", result != 0)
            return nxt
        if mnemonic == "inc":
            dst = self.reg(ops[0])
            result = (cpu.r[dst] + 1) & 0xFF
            cpu.r[dst] = result
            cpu.set_flag("V", result == 0x80)
            cpu.set_flag("N", result >> 7)
            cpu.set_flag("Z", result == 0)
            cpu.set_flag("S", cpu.flag("N") ^ cpu.flag("V"))
            return nxt
        if mnemonic == "dec":
            dst = self.reg(ops[0])
            result = (cpu.r[dst] - 1) & 0xFF
            cpu.r[dst] = result
            cpu.set_flag("V", result == 0x7F)
            cpu.set_flag("N", result >> 7)
            cpu.set_flag("Z", result == 0)
            cpu.set_flag("S", cpu.flag("N") ^ cpu.flag("V"))
            return nxt
        if mnemonic in ("adiw", "sbiw"):
            dst, imm = self.reg(ops[0]), immediate(ops[1])
            before = self.pair(cpu, dst)
            after = (before + imm) if mnemonic == "adiw" else (before - imm)
            self.set_pair(cpu, dst, after)
            result = after & 0xFFFF
            if mnemonic == "adiw":
                cpu.set_flag("V", (~before & result & 0x8000) != 0)
                cpu.set_flag("C", (~result & before & 0x8000) != 0)
            else:
                cpu.set_flag("V", (before & ~result & 0x8000) != 0)
                cpu.set_flag("C", (result & ~before & 0x8000) != 0)
            cpu.set_flag("N", result >> 15)
            cpu.set_flag("Z", result == 0)
            cpu.set_flag("S", cpu.flag("N") ^ cpu.flag("V"))
            return nxt
        if mnemonic in ("lsl", "lsr", "asr", "rol", "ror"):
            dst = self.reg(ops[0])
            value = cpu.r[dst]
            if mnemonic == "lsl":
                cpu.r[dst] = self.add_flags(cpu, value, value, 0, value + value)
                return nxt
            carry_in = cpu.flag("C")
            if mnemonic == "lsr":
                cpu.set_flag("C", value & 1)
                result = value >> 1
            elif mnemonic == "asr":
                cpu.set_flag("C", value & 1)
                result = (value >> 1) | (value & 0x80)
            elif mnemonic == "rol":
                cpu.set_flag("C", value >> 7)
                result = ((value << 1) | carry_in) & 0xFF
            else:
                cpu.set_flag("C", value & 1)
                result = (value >> 1) | (carry_in << 7)
            cpu.r[dst] = result
            cpu.set_flag("N", result >> 7)
            cpu.set_flag("Z", result == 0)
            cpu.set_flag("V", cpu.flag("N") ^ cpu.flag("C"))
            cpu.set_flag("S", cpu.flag("N") ^ cpu.flag("V"))
            return nxt
        if mnemonic in ("mul", "muls", "mulsu", "fmul", "fmuls", "fmulsu"):
            dst, src = self.reg(ops[0]), self.reg(ops[1])
            left, right = cpu.r[dst], cpu.r[src]
            if mnemonic in ("muls", "fmuls"):
                product = self.signed8(left) * self.signed8(right)
            elif mnemonic in ("mulsu", "fmulsu"):
                product = self.signed8(left) * right
            else:
                product = left * right
            if mnemonic.startswith("fmul"):
                cpu.set_flag("C", (product >> 15) & 1)
                product = (product << 1) & 0xFFFF
            else:
                product &= 0xFFFF
                cpu.set_flag("C", product >> 15)
            cpu.r[0], cpu.r[1] = product & 0xFF, product >> 8
            cpu.set_flag("Z", product == 0)
            return nxt
        if mnemonic == "bld":
            dst, bit = self.reg(ops[0]), immediate(ops[1])
            mask = 1 << bit
            cpu.r[dst] = (cpu.r[dst] | mask) if cpu.flag("T") else (cpu.r[dst] & ~mask)
            return nxt
        if mnemonic == "bst":
            cpu.set_flag("T", (cpu.r[self.reg(ops[0])] >> immediate(ops[1])) & 1)
            return nxt
        if mnemonic == "in":
            cpu.r[self.reg(ops[0])] = cpu.memory.read(immediate(ops[1]) + 0x20, 1)
            return nxt
        if mnemonic == "out":
            cpu.memory.write(immediate(ops[0]) + 0x20, 1, cpu.r[self.reg(ops[1])])
            return nxt
        if mnemonic in ("sbi", "cbi"):
            address = immediate(ops[0]) + 0x20
            bit = 1 << immediate(ops[1])
            value = cpu.memory.read(address, 1)
            cpu.memory.write(address, 1, value | bit if mnemonic == "sbi" else value & ~bit)
            return nxt
        if mnemonic in ("sbic", "sbis"):
            bit = (cpu.memory.read(immediate(ops[0]) + 0x20, 1) >> immediate(ops[1])) & 1
            if bit == (1 if mnemonic == "sbis" else 0):
                cpu.skip = True
            return nxt
        if mnemonic in ("sbrc", "sbrs"):
            bit = (cpu.r[self.reg(ops[0])] >> immediate(ops[1])) & 1
            if bit == (1 if mnemonic == "sbrs" else 0):
                cpu.skip = True
            return nxt
        if mnemonic == "cpse":
            if cpu.r[self.reg(ops[0])] == cpu.r[self.reg(ops[1])]:
                cpu.skip = True
            return nxt
        if mnemonic == "push":
            cpu.memory.write(cpu.sp, 1, cpu.r[self.reg(ops[0])])
            cpu.sp = (cpu.sp - 1) & 0xFFFF
            return nxt
        if mnemonic == "pop":
            cpu.sp = (cpu.sp + 1) & 0xFFFF
            cpu.r[self.reg(ops[0])] = cpu.memory.read(cpu.sp, 1)
            return nxt
        if mnemonic in ("ld", "st", "ldd", "std"):
            return self.transfer(cpu, mnemonic, ops, nxt)
        if mnemonic == "lds":
            cpu.r[self.reg(ops[0])] = cpu.memory.read(immediate(ops[1]), 1)
            return nxt
        if mnemonic == "sts":
            cpu.memory.write(immediate(ops[0]), 1, cpu.r[self.reg(ops[1])])
            return nxt
        if mnemonic in ("lpm", "elpm"):
            if not ops:
                cpu.r[0] = cpu.memory.read(self.pair(cpu, 30), 1)
            else:
                low, post, _ = self.pointer(cpu, ops[1])
                address = self.pair(cpu, low)
                cpu.r[self.reg(ops[0])] = cpu.memory.read(address, 1)
                if post:
                    self.set_pair(cpu, low, address + 1)
            return nxt
        if mnemonic in ("lac", "las", "lat", "xch"):
            address = self.pair(cpu, 30)
            old = cpu.memory.read(address, 1)
            rd = self.reg(ops[1])
            value = cpu.r[rd]
            updated = {"lac": old & ~value, "las": old | value, "lat": old ^ value, "xch": value}[mnemonic]
            cpu.memory.write(address, 1, updated)
            cpu.r[rd] = old
            return nxt
        if mnemonic in ("rjmp", "jmp", "ijmp", "eijmp"):
            if mnemonic in ("ijmp", "eijmp"):
                raise ValueError("indirect jumps need a code address the example does not name")
            return self.target(labels, ops[0])
        if mnemonic in ("rcall", "call"):
            cpu.memory.write(cpu.sp, 1, (nxt >> 8) & 0xFF)
            cpu.memory.write((cpu.sp - 1) & 0xFFFF, 1, nxt & 0xFF)
            cpu.sp = (cpu.sp - 2) & 0xFFFF
            return self.target(labels, ops[0])
        if mnemonic in ("ret", "reti"):
            low = cpu.memory.read((cpu.sp + 1) & 0xFFFF, 1)
            high = cpu.memory.read((cpu.sp + 2) & 0xFFFF, 1)
            cpu.sp = (cpu.sp + 2) & 0xFFFF
            if mnemonic == "reti":
                cpu.set_flag("I", 1)
            return low | (high << 8)
        raise ValueError(f"the AVR evaluator does not implement {text!r}")

    def transfer(self, cpu, mnemonic, ops, nxt):
        if mnemonic in ("ld", "st"):
            rd = self.reg(ops[0] if mnemonic == "ld" else ops[1])
            pointer = ops[1] if mnemonic == "ld" else ops[0]
            disp = 0
        else:
            rd = self.reg(ops[0] if mnemonic == "ldd" else ops[1])
            pointer = ops[1] if mnemonic == "ldd" else ops[0]
            base, _, offset = pointer.partition("+")
            pointer, disp = base, immediate(offset)
        low, post, pre = self.pointer(cpu, pointer)
        address = self.pair(cpu, low)
        if pre:
            address = (address - 1) & 0xFFFF
            self.set_pair(cpu, low, address)
        address = (address + disp) & 0xFFFF
        if mnemonic in ("ld", "ldd"):
            cpu.r[rd] = cpu.memory.read(address, 1)
        else:
            cpu.memory.write(address, 1, cpu.r[rd])
        if post:
            self.set_pair(cpu, low, (self.pair(cpu, low) + 1) & 0xFFFF)
        return nxt

    @staticmethod
    def signed8(value):
        return value - 256 if value & 0x80 else value

    @staticmethod
    def target(labels, name):
        if name not in labels:
            raise ValueError(f"unknown label {name!r}")
        return labels[name]


# --------------------------------------------------------------------------
# M68000
# --------------------------------------------------------------------------

M68K_FLAGS = ("X", "N", "Z", "V", "C")
M68K_COND = {
    "t": lambda c: True, "f": lambda c: False,
    "hi": lambda c: not c.flag("C") and not c.flag("Z"),
    "ls": lambda c: c.flag("C") or c.flag("Z"),
    "cc": lambda c: not c.flag("C"), "cs": lambda c: c.flag("C"),
    "ne": lambda c: not c.flag("Z"), "eq": lambda c: c.flag("Z"),
    "vc": lambda c: not c.flag("V"), "vs": lambda c: c.flag("V"),
    "pl": lambda c: not c.flag("N"), "mi": lambda c: c.flag("N"),
    "ge": lambda c: c.flag("N") == c.flag("V"),
    "lt": lambda c: c.flag("N") != c.flag("V"),
    "gt": lambda c: not c.flag("Z") and c.flag("N") == c.flag("V"),
    "le": lambda c: c.flag("Z") or c.flag("N") != c.flag("V"),
}


class M68kCpu:
    def __init__(self):
        self.d = [0] * 8
        self.a = [0] * 8
        self.ccr = 0

    def flag(self, name):
        return (self.ccr >> {"C": 0, "V": 1, "Z": 2, "N": 3, "X": 4}[name]) & 1

    def set_flag(self, name, value):
        bit = {"C": 0, "V": 1, "Z": 2, "N": 3, "X": 4}[name]
        self.ccr = (self.ccr | (1 << bit)) if value else (self.ccr & ~(1 << bit))


class M68kRunner(CpuRunner):
    """M68000 user instructions, big-endian, sizes .b .w .l. Supervisor
    returns and traps are outside the evaluator."""
    family = "m68k"
    endian = "big"
    flags = M68K_FLAGS

    def fresh(self):
        return M68kCpu()

    def load(self, cpu, name, value):
        if name in M68K_FLAGS:
            cpu.set_flag(name, value)
            return
        kind, index = self.reg(name)
        if kind == "d":
            cpu.d[index] = value & 0xFFFFFFFF
        else:
            cpu.a[index] = value & 0xFFFFFFFF

    def read(self, cpu, name):
        if name in M68K_FLAGS:
            return cpu.flag(name)
        kind, index = self.reg(name)
        return cpu.d[index] if kind == "d" else cpu.a[index]

    @staticmethod
    def reg(name):
        name = name.lower().lstrip("%")
        if name == "sp":
            return "a", 7
        match = re.fullmatch(r"([da])([0-7])", name)
        if not match:
            raise ValueError(f"unknown M68000 register {name!r}")
        return match.group(1), int(match.group(2))

    @staticmethod
    def sized(mnemonic):
        if "." in mnemonic:
            stem, size = mnemonic.split(".", 1)
            return stem, {"b": 1, "w": 2, "l": 4}[size]
        return mnemonic, 2

    @staticmethod
    def mask(width):
        return (1 << (8 * width)) - 1

    @staticmethod
    def sign(value, width):
        bit = 1 << (8 * width - 1)
        value &= (bit << 1) - 1
        return value - (bit << 1) if value & bit else value

    def logic_flags(self, cpu, result, width):
        result &= self.mask(width)
        cpu.set_flag("N", result >> (8 * width - 1))
        cpu.set_flag("Z", result == 0)
        cpu.set_flag("V", 0)
        cpu.set_flag("C", 0)
        return result

    def add_flags(self, cpu, left, right, result, width, extend):
        mask = self.mask(width)
        sign = 1 << (8 * width - 1)
        full = result
        result &= mask
        cpu.set_flag("C", full > mask)
        cpu.set_flag("X", full > mask)
        cpu.set_flag("V", (~(left ^ right) & (left ^ result) & sign) != 0)
        cpu.set_flag("N", result & sign != 0)
        zero = result == 0
        cpu.set_flag("Z", (cpu.flag("Z") and zero) if extend else zero)
        return result

    def sub_flags(self, cpu, left, right, result, width, extend):
        mask = self.mask(width)
        sign = 1 << (8 * width - 1)
        borrow = result < 0
        result &= mask
        cpu.set_flag("C", borrow)
        cpu.set_flag("X", borrow)
        cpu.set_flag("V", ((left ^ right) & (left ^ result) & sign) != 0)
        cpu.set_flag("N", result & sign != 0)
        zero = result == 0
        cpu.set_flag("Z", (cpu.flag("Z") and zero) if extend else zero)
        return result

    def ea_read(self, cpu, operand, width):
        kind, payload = self.ea(cpu, operand, width, write=False)
        return payload

    def ea_write(self, cpu, operand, width, value):
        self.ea(cpu, operand, width, write=True, value=value)

    def ea(self, cpu, operand, width, write, value=0):
        text = operand.strip()
        if text.startswith("#"):
            if write:
                raise ValueError("cannot write an immediate")
            return "imm", immediate(text) & self.mask(width)
        if re.fullmatch(r"%?[da][0-7]|%?sp", text, re.I):
            kind, index = self.reg(text)
            if kind == "d":
                if write:
                    cpu.d[index] = (cpu.d[index] & ~self.mask(width)) | (value & self.mask(width))
                    return "dn", None
                return "dn", cpu.d[index] & self.mask(width)
            if write:
                # Address-register writes are 32-bit; a word source is sign-extended.
                cpu.a[index] = value & 0xFFFFFFFF if width == 4 else self.sign(value, width) & 0xFFFFFFFF
                return "an", None
            return "an", cpu.a[index] & self.mask(width)
        address, update = self.address(cpu, text, width)
        if write:
            cpu.memory.write(address, width, value)
        else:
            value = cpu.memory.read(address, width)
        if update is not None:
            cpu.a[update[0]] = update[1]
        return "mem", value

    def address(self, cpu, text, width):
        text = text.strip()
        match = re.fullmatch(r"-\(%?(a[0-7]|sp)\)", text, re.I)
        if match:
            _, index = self.reg(match.group(1))
            step = 2 if width == 1 and index == 7 else width
            address = (cpu.a[index] - step) & 0xFFFFFFFF
            return address, (index, address)
        match = re.fullmatch(r"\(%?(a[0-7]|sp)\)\+", text, re.I)
        if match:
            _, index = self.reg(match.group(1))
            step = 2 if width == 1 and index == 7 else width
            address = cpu.a[index]
            return address, (index, (address + step) & 0xFFFFFFFF)
        match = re.fullmatch(r"\(%?(a[0-7]|sp)\)", text, re.I)
        if match:
            _, index = self.reg(match.group(1))
            return cpu.a[index], None
        match = re.fullmatch(r"(-?(?:0x)?[0-9a-fA-F]+)\(%?(a[0-7]|sp)\)", text, re.I)
        if match:
            _, index = self.reg(match.group(2))
            return (cpu.a[index] + immediate(match.group(1))) & 0xFFFFFFFF, None
        match = re.fullmatch(r"(-?(?:0x)?[0-9a-fA-F]+)", text)
        if match:
            return immediate(text) & 0xFFFFFFFF, None
        raise ValueError(f"unknown M68000 operand {text!r}")

    def step(self, cpu, program, labels, index):
        text = program[index]
        mnemonic, _, rest = text.partition(" ")
        stem, width = self.sized(mnemonic.lower())
        ops = split_operands(rest) if rest else []
        nxt = index + 1

        if stem == "nop":
            return nxt
        if stem in ("move", "movea"):
            dest_is_addr = stem == "movea" or re.fullmatch(r"%?a[0-7]|%?sp", ops[1], re.I)
            source_width = 2 if dest_is_addr and width == 2 else width
            source = self.ea_read(cpu, ops[0], source_width)
            if dest_is_addr:
                extended = source if source_width == 4 else self.sign(source, 2) & 0xFFFFFFFF
                self.ea_write(cpu, ops[1], 4, extended)
                return nxt
            self.ea_write(cpu, ops[1], width, source)
            self.logic_flags(cpu, source, width)
            return nxt
        if stem == "moveq":
            _, index_d = self.reg(ops[1])
            value = immediate(ops[0]) & 0xFF
            cpu.d[index_d] = self.sign(value, 1) & 0xFFFFFFFF
            self.logic_flags(cpu, cpu.d[index_d], 4)
            return nxt
        if stem in ("add", "addi", "addq", "adda", "sub", "subi", "subq", "suba",
                    "and", "andi", "or", "ori", "eor", "eori", "cmp", "cmpi", "cmpa", "cmpm"):
            return self.arith(cpu, stem, width, ops, nxt)
        if stem in ("addx", "subx"):
            left = self.ea_read(cpu, ops[1], width)
            right = self.ea_read(cpu, ops[0], width)
            carry = cpu.flag("X")
            if stem == "addx":
                result = self.add_flags(cpu, left, right, left + right + carry, width, True)
            else:
                result = self.sub_flags(cpu, left, right, left - right - carry, width, True)
            self.ea_write(cpu, ops[1], width, result)
            return nxt
        if stem in ("clr", "neg", "negx", "not", "tst", "ext", "extb", "swap", "tas"):
            return self.unary(cpu, stem, width, ops, nxt)
        if stem in ("asl", "asr", "lsl", "lsr", "rol", "ror", "roxl", "roxr"):
            return self.shift(cpu, stem, width, ops, nxt)
        if stem in ("mulu", "muls"):
            _, index_d = self.reg(ops[1])
            left = cpu.d[index_d] & 0xFFFF
            right = self.ea_read(cpu, ops[0], 2)
            if stem == "muls":
                product = self.sign(left, 2) * self.sign(right, 2)
            else:
                product = left * right
            cpu.d[index_d] = product & 0xFFFFFFFF
            self.logic_flags(cpu, product & 0xFFFFFFFF, 4)
            return nxt
        if stem in ("divu", "divs"):
            _, index_d = self.reg(ops[1])
            divisor = self.ea_read(cpu, ops[0], 2)
            if divisor == 0:
                raise ValueError("division by zero")
            dividend = cpu.d[index_d]
            if stem == "divs":
                quotient = int(self.sign(dividend, 4) / self.sign(divisor, 2))
                remainder = self.sign(dividend, 4) - quotient * self.sign(divisor, 2)
                fits = -0x8000 <= quotient <= 0x7FFF
            else:
                quotient, remainder = divmod(dividend, divisor)
                fits = 0 <= quotient <= 0xFFFF
            if not fits:
                cpu.set_flag("V", 1)
                return nxt
                cpu.set_flag("V", 1)
                return nxt
            cpu.d[index_d] = ((remainder & 0xFFFF) << 16) | (quotient & 0xFFFF)
            self.logic_flags(cpu, quotient & 0xFFFF, 2)
            return nxt
        if stem == "lea":
            address, _ = self.address(cpu, ops[0], 4)
            _, index_a = self.reg(ops[1])
            cpu.a[index_a] = address
            return nxt
        if stem == "pea":
            address, _ = self.address(cpu, ops[0], 4)
            cpu.a[7] = (cpu.a[7] - 4) & 0xFFFFFFFF
            cpu.memory.write(cpu.a[7], 4, address)
            return nxt
        if stem in ("btst", "bset", "bclr", "bchg"):
            bit = self.ea_read(cpu, ops[0], 4)
            dest_width = 4 if re.fullmatch(r"%?d[0-7]", ops[1], re.I) else 1
            bit &= 31 if dest_width == 4 else 7
            value = self.ea_read(cpu, ops[1], dest_width)
            cpu.set_flag("Z", ((value >> bit) & 1) == 0)
            if stem != "btst":
                if stem == "bset":
                    value |= 1 << bit
                elif stem == "bclr":
                    value &= ~(1 << bit)
                else:
                    value ^= 1 << bit
                self.ea_write(cpu, ops[1], dest_width, value)
            return nxt
        if stem == "exg":
            self.exchange(cpu, ops[0], ops[1])
            return nxt
        if stem == "bra" or (stem.startswith("b") and stem[1:] in M68K_COND):
            cond = "t" if stem == "bra" else stem[1:]
            if M68K_COND[cond](cpu):
                return self.target(labels, ops[0])
            return nxt
        if stem.startswith("s") and stem[1:] in M68K_COND:
            self.ea_write(cpu, ops[0], 1, 0xFF if M68K_COND[stem[1:]](cpu) else 0)
            return nxt
        if stem.startswith("db") and stem[2:] in M68K_COND:
            if M68K_COND[stem[2:]](cpu):
                return nxt
            _, index_d = self.reg(ops[0])
            count = ((cpu.d[index_d] & 0xFFFF) - 1) & 0xFFFF
            cpu.d[index_d] = (cpu.d[index_d] & 0xFFFF0000) | count
            if count != 0xFFFF:
                return self.target(labels, ops[1])
            return nxt
        if stem == "jmp":
            return self.target(labels, ops[0])
        if stem == "jsr":
            cpu.a[7] = (cpu.a[7] - 4) & 0xFFFFFFFF
            cpu.memory.write(cpu.a[7], 4, CODE + 2 * nxt)
            return self.target(labels, ops[0])
        if stem == "bsr":
            cpu.a[7] = (cpu.a[7] - 4) & 0xFFFFFFFF
            cpu.memory.write(cpu.a[7], 4, CODE + 2 * nxt)
            return self.target(labels, ops[0])
        if stem == "rts":
            target = cpu.memory.read(cpu.a[7], 4)
            cpu.a[7] = (cpu.a[7] + 4) & 0xFFFFFFFF
            return (target - CODE) // 2
        if stem == "link":
            _, index_a = self.reg(ops[0])
            cpu.a[7] = (cpu.a[7] - 4) & 0xFFFFFFFF
            cpu.memory.write(cpu.a[7], 4, cpu.a[index_a])
            cpu.a[index_a] = cpu.a[7]
            cpu.a[7] = (cpu.a[7] + self.sign(immediate(ops[1]), 2)) & 0xFFFFFFFF
            return nxt
        if stem == "unlk":
            _, index_a = self.reg(ops[0])
            cpu.a[7] = cpu.a[index_a]
            cpu.a[index_a] = cpu.memory.read(cpu.a[7], 4)
            cpu.a[7] = (cpu.a[7] + 4) & 0xFFFFFFFF
            return nxt
        raise ValueError(f"the M68000 evaluator does not implement {text!r}")

    def arith(self, cpu, stem, width, ops, nxt):
        if stem == "cmpm":
            right = self.ea_read(cpu, ops[0], width)
            left = self.ea_read(cpu, ops[1], width)
            self.sub_flags(cpu, left, right, left - right, width, False)
            return nxt
        dest = ops[1]
        source = self.ea_read(cpu, ops[0], 4 if stem in ("adda", "suba", "cmpa") else width)
        if stem in ("adda", "suba", "cmpa"):
            width = 4 if width == 4 or stem.endswith("a") and "." not in stem else width
            source = self.sign(source, 2) & 0xFFFFFFFF if width == 2 else source
            width = 4
        left = self.ea_read(cpu, dest, width)
        if stem in ("add", "addi", "addq", "adda"):
            result = left + source
            if stem == "adda":
                self.ea_write(cpu, dest, 4, result & 0xFFFFFFFF)
            else:
                self.ea_write(cpu, dest, width, self.add_flags(cpu, left, source, result, width, False))
            return nxt
        if stem in ("sub", "subi", "subq", "suba", "cmp", "cmpi", "cmpa"):
            result = left - source
            if stem.startswith("cmp"):
                self.sub_flags(cpu, left, source, result, width, False)
            elif stem == "suba":
                self.ea_write(cpu, dest, 4, result & 0xFFFFFFFF)
            else:
                self.ea_write(cpu, dest, width, self.sub_flags(cpu, left, source, result, width, False))
            return nxt
        result = {"and": left & source, "andi": left & source, "or": left | source, "ori": left | source,
                  "eor": left ^ source, "eori": left ^ source}[stem]
        self.ea_write(cpu, dest, width, result)
        self.logic_flags(cpu, result, width)
        return nxt

    def unary(self, cpu, stem, width, ops, nxt):
        if stem == "swap":
            _, index_d = self.reg(ops[0])
            value = cpu.d[index_d]
            cpu.d[index_d] = ((value & 0xFFFF) << 16) | (value >> 16)
            self.logic_flags(cpu, cpu.d[index_d], 4)
            return nxt
        if stem in ("ext", "extb"):
            _, index_d = self.reg(ops[0])
            if stem == "extb":
                value = self.sign(cpu.d[index_d], 1) & 0xFFFFFFFF
                width = 4
            elif width == 2:
                value = self.sign(cpu.d[index_d], 1) & 0xFFFF
                cpu.d[index_d] = (cpu.d[index_d] & 0xFFFF0000) | value
                self.logic_flags(cpu, value, 2)
                return nxt
            else:
                value = self.sign(cpu.d[index_d], 2) & 0xFFFFFFFF
                width = 4
            cpu.d[index_d] = value
            self.logic_flags(cpu, value, width)
            return nxt
        value = self.ea_read(cpu, ops[0], width)
        if stem == "tas":
            self.logic_flags(cpu, value, 1)
            self.ea_write(cpu, ops[0], 1, value | 0x80)
            return nxt
        if stem == "clr":
            self.ea_write(cpu, ops[0], width, 0)
            cpu.set_flag("N", 0)
            cpu.set_flag("Z", 1)
            cpu.set_flag("V", 0)
            cpu.set_flag("C", 0)
            return nxt
        if stem == "tst":
            self.logic_flags(cpu, value, width)
            return nxt
        if stem == "not":
            result = self.logic_flags(cpu, value ^ self.mask(width), width)
            self.ea_write(cpu, ops[0], width, result)
            return nxt
        if stem == "neg":
            result = self.sub_flags(cpu, 0, value, -value, width, False)
            self.ea_write(cpu, ops[0], width, result)
            return nxt
        result = self.sub_flags(cpu, 0, value, -value - cpu.flag("X"), width, True)
        self.ea_write(cpu, ops[0], width, result)
        return nxt

    def shift(self, cpu, stem, width, ops, nxt):
        if len(ops) == 1:
            count, dest = 1, ops[0]
        elif ops[0].startswith("#") or re.fullmatch(r"-?\d+", ops[0]):
            count, dest = immediate(ops[0]) & 63, ops[1]
        else:
            count, dest = self.ea_read(cpu, ops[0], 4) & 63, ops[1]
        value = self.ea_read(cpu, dest, width)
        bits = 8 * width
        mask = self.mask(width)
        if count == 0:
            cpu.set_flag("V", 0)
            cpu.set_flag("C", cpu.flag("X") if stem in ("roxl", "roxr") else 0)
            self.logic_flags(cpu, value, width)
            if stem in ("roxl", "roxr"):
                cpu.set_flag("C", cpu.flag("X"))
            return nxt
        carry = 0
        result = value
        overflow = 0
        for _ in range(count):
            if stem == "asl":
                carry = (result >> (bits - 1)) & 1
                shifted = (result << 1) & mask
                overflow |= carry != ((shifted >> (bits - 1)) & 1)
                result = shifted
            elif stem == "asr":
                carry = result & 1
                result = (result >> 1) | (result & (1 << (bits - 1)))
            elif stem == "lsl":
                carry = (result >> (bits - 1)) & 1
                result = (result << 1) & mask
            elif stem == "lsr":
                carry = result & 1
                result >>= 1
            elif stem == "rol":
                carry = (result >> (bits - 1)) & 1
                result = ((result << 1) | carry) & mask
            elif stem == "ror":
                carry = result & 1
                result = (result >> 1) | (carry << (bits - 1))
            elif stem == "roxl":
                carry = (result >> (bits - 1)) & 1
                result = ((result << 1) | cpu.flag("X")) & mask
                cpu.set_flag("X", carry)
            else:
                carry = result & 1
                result = (result >> 1) | (cpu.flag("X") << (bits - 1))
                cpu.set_flag("X", carry)
        self.ea_write(cpu, dest, width, result)
        cpu.set_flag("C", carry)
        if stem not in ("roxl", "roxr"):
            cpu.set_flag("X", carry)
        cpu.set_flag("V", overflow if stem == "asl" else 0)
        cpu.set_flag("N", (result >> (bits - 1)) & 1)
        cpu.set_flag("Z", (result & mask) == 0)
        return nxt

    def exchange(self, cpu, left, right):
        lk, li = self.reg(left)
        rk, ri = self.reg(right)
        lv = cpu.d[li] if lk == "d" else cpu.a[li]
        rv = cpu.d[ri] if rk == "d" else cpu.a[ri]
        if lk == "d":
            cpu.d[li] = rv
        else:
            cpu.a[li] = rv
        if rk == "d":
            cpu.d[ri] = lv
        else:
            cpu.a[ri] = lv

    @staticmethod
    def target(labels, name):
        if name not in labels:
            raise ValueError(f"unknown label {name!r}")
        return labels[name]


# --------------------------------------------------------------------------
# SPARC
# --------------------------------------------------------------------------

SPARC_FLAGS = ("N", "Z", "V", "C")
SPARC_COND = {
    "a": lambda c: True, "n": lambda c: False,
    "e": lambda c: c.flag("Z"), "ne": lambda c: not c.flag("Z"),
    "cs": lambda c: c.flag("C"), "cc": lambda c: not c.flag("C"),
    "vs": lambda c: c.flag("V"), "vc": lambda c: not c.flag("V"),
    "neg": lambda c: c.flag("N"), "pos": lambda c: not c.flag("N"),
    "gu": lambda c: not c.flag("C") and not c.flag("Z"),
    "leu": lambda c: c.flag("C") or c.flag("Z"),
    "ge": lambda c: c.flag("N") == c.flag("V"),
    "l": lambda c: c.flag("N") != c.flag("V"),
    "g": lambda c: not c.flag("Z") and c.flag("N") == c.flag("V"),
    "le": lambda c: c.flag("Z") or c.flag("N") != c.flag("V"),
}


class SparcCpu:
    def __init__(self):
        self.g = [0] * 8
        self.windows = [[0] * 16 for _ in range(8)]  # outs then locals? see runner
        self.cwp = 0
        self.y = 0
        self.icc = 0
        self.f = [0] * 32

    def flag(self, name):
        return (self.icc >> {"C": 0, "V": 1, "Z": 2, "N": 3}[name]) & 1

    def set_flag(self, name, value):
        bit = {"C": 0, "V": 1, "Z": 2, "N": 3}[name]
        self.icc = (self.icc | (1 << bit)) if value else (self.icc & ~(1 << bit))


class SparcRunner(CpuRunner):
    """SPARC V8, 32-bit, big-endian. Every control transfer has a delay slot,
    written as the next line. `,a` annuls that slot. Eight register windows."""
    family = "sparc"
    endian = "big"
    flags = SPARC_FLAGS

    def fresh(self):
        return SparcCpu()

    def load(self, cpu, name, value):
        if name in SPARC_FLAGS:
            cpu.set_flag(name, value)
            return
        if name == "y":
            cpu.y = value & 0xFFFFFFFF
            return
        if re.fullmatch(r"f([0-9]|[12][0-9]|3[01])", name):
            cpu.f[int(name[1:])] = value & 0xFFFFFFFF
            return
        self.write_reg(cpu, name, value)

    def read(self, cpu, name):
        if name in SPARC_FLAGS:
            return cpu.flag(name)
        if name == "y":
            return cpu.y
        if re.fullmatch(r"f([0-9]|[12][0-9]|3[01])", name):
            return cpu.f[int(name[1:])]
        return self.read_reg(cpu, name)

    def number(self, name):
        name = name.lower().lstrip("%")
        aliases = {"sp": "o6", "fp": "i6"}
        name = aliases.get(name, name)
        match = re.fullmatch(r"([goli])([0-7])", name)
        if not match:
            raise ValueError(f"unknown SPARC register {name!r}")
        base = {"g": 0, "o": 8, "l": 16, "i": 24}[match.group(1)]
        return base + int(match.group(2))

    def read_reg(self, cpu, name):
        index = self.number(name)
        if index == 0:
            return 0
        if index < 8:
            return cpu.g[index]
        window = cpu.windows[cpu.cwp]
        if index < 16:  # out: this window's outs are the next window's ins
            return cpu.windows[(cpu.cwp - 1) % 8][index - 8]
        if index < 24:
            return window[index - 8]
        return window[index - 24]

    def write_reg(self, cpu, name, value):
        index = self.number(name)
        value &= 0xFFFFFFFFFFFFFFFF
        if index == 0:
            return
        if index < 8:
            cpu.g[index] = value
            return
        if index < 16:
            cpu.windows[(cpu.cwp - 1) % 8][index - 8] = value
            return
        if index < 24:
            cpu.windows[cpu.cwp][index - 8] = value
            return
        cpu.windows[cpu.cwp][index - 24] = value

    def operand(self, cpu, text):
        text = text.strip()
        if text.startswith("%") or re.fullmatch(r"[goli][0-7]|sp|fp|y", text.lstrip("%"), re.I):
            return self.read_reg(cpu, text) if text.lstrip("%").lower() != "y" else cpu.y
        return immediate(text) & 0xFFFFFFFF

    def address(self, cpu, text):
        inner = text.strip()
        if inner.startswith("[") and inner.endswith("]"):
            inner = inner[1:-1]
        parts = [part.strip() for part in inner.split("+")]
        total = 0
        for part in parts:
            total = (total + self.operand(cpu, part)) & 0xFFFFFFFF
        return total

    def set_icc_add(self, cpu, left, right, result):
        result32 = result & 0xFFFFFFFF
        cpu.set_flag("N", result32 >> 31)
        cpu.set_flag("Z", result32 == 0)
        cpu.set_flag("V", (~(left ^ right) & (left ^ result32) & 0x80000000) != 0)
        cpu.set_flag("C", result > 0xFFFFFFFF)
        return result32

    def set_icc_sub(self, cpu, left, right, result):
        result32 = result & 0xFFFFFFFF
        cpu.set_flag("N", result32 >> 31)
        cpu.set_flag("Z", result32 == 0)
        cpu.set_flag("V", ((left ^ right) & (left ^ result32) & 0x80000000) != 0)
        cpu.set_flag("C", left < right)
        return result32

    def set_icc_logic(self, cpu, result):
        result &= 0xFFFFFFFF
        cpu.set_flag("N", result >> 31)
        cpu.set_flag("Z", result == 0)
        cpu.set_flag("V", 0)
        cpu.set_flag("C", 0)
        return result

    def step(self, cpu, program, labels, index):
        return self.execute(cpu, program, labels, index, delay=True)

    def execute(self, cpu, program, labels, index, delay):
        text = program[index]
        raw = text.replace(",", " ").split()
        mnemonic = raw[0].lower()
        annul = False
        if mnemonic.endswith(",a") or ",a" in mnemonic:
            annul = True
            mnemonic = mnemonic.split(",")[0]
        # `ba,a target` is split above only if written without a space; handle both.
        rest = text[len(raw[0]):].strip()
        if rest.startswith(","):
            flags, _, rest = rest[1:].partition(" ")
            if "a" in flags.split(","):
                annul = True
            rest = rest.strip()
        ops = split_operands(rest) if rest else []
        mnemonic = mnemonic.split(",")[0]
        nxt = index + 1

        taken = None
        writeback = None
        if mnemonic == "nop":
            pass
        elif mnemonic == "sethi":
            writeback = (ops[1], (immediate(ops[0]) & 0x3FFFFF) << 10)
        elif mnemonic == "mov":
            writeback = (ops[1], self.operand(cpu, ops[0]))
        elif mnemonic in ("add", "addcc", "addx", "addxcc", "sub", "subcc", "subx", "subxcc"):
            left, right = self.operand(cpu, ops[0]), self.operand(cpu, ops[1])
            carry = cpu.flag("C") if "x" in mnemonic else 0
            if mnemonic.startswith("add"):
                result = left + right + carry
                if mnemonic.endswith("cc"):
                    result = self.set_icc_add(cpu, left, right + carry, result)
                else:
                    result &= 0xFFFFFFFF
            else:
                result = left - right - carry
                if mnemonic.endswith("cc"):
                    result = self.set_icc_sub(cpu, left, right + carry, result)
                else:
                    result &= 0xFFFFFFFF
            writeback = (ops[2], result)
        elif mnemonic in ("and", "andcc", "andn", "andncc", "or", "orcc", "orn", "orncc",
                          "xor", "xorcc", "xnor", "xnorcc"):
            left, right = self.operand(cpu, ops[0]), self.operand(cpu, ops[1])
            table = {
                "and": left & right, "andn": left & ~right, "or": left | right, "orn": left | ~right,
                "xor": left ^ right, "xnor": ~(left ^ right),
            }
            result = table[mnemonic.replace("cc", "")] & 0xFFFFFFFF
            if mnemonic.endswith("cc"):
                result = self.set_icc_logic(cpu, result)
            writeback = (ops[2], result)
        elif mnemonic in ("sll", "srl", "sra", "sllx", "srlx", "srax"):
            left, right = self.operand(cpu, ops[0]), self.operand(cpu, ops[1])
            wide = mnemonic.endswith("x")
            right &= 63 if wide else 31
            bits = 64 if wide else 32
            mask = (1 << bits) - 1
            left &= mask
            if mnemonic.startswith("sll"):
                result = (left << right) & mask
            elif mnemonic.startswith("srl"):
                result = left >> right
            else:
                sign = 1 << (bits - 1)
                signed = left - (1 << bits) if left & sign else left
                result = (signed >> right) & mask
            writeback = (ops[2], result)
        elif mnemonic.startswith("mov") and mnemonic[3:] in SPARC_COND:
            if SPARC_COND[mnemonic[3:]](cpu):
                writeback = (ops[1], self.operand(cpu, ops[0]))
        elif mnemonic in ("movrz", "movrlez", "movrlz", "movrnz", "movrgz", "movrgez"):
            value = self.signed32(self.read_reg(cpu, ops[0]))
            tests = {"movrz": value == 0, "movrlez": value <= 0, "movrlz": value < 0,
                     "movrnz": value != 0, "movrgz": value > 0, "movrgez": value >= 0}
            if tests[mnemonic]:
                writeback = (ops[2], self.operand(cpu, ops[1]))
        elif mnemonic == "popc":
            writeback = (ops[1], bin(self.operand(cpu, ops[0])).count("1"))
        elif mnemonic in ("mulx",):
            writeback = (ops[2], (self.operand(cpu, ops[0]) * self.operand(cpu, ops[1])) & 0xFFFFFFFFFFFFFFFF)
        elif mnemonic in ("udivx", "sdivx"):
            left, right = self.operand(cpu, ops[0]), self.operand(cpu, ops[1])
            if right == 0:
                raise ValueError("division by zero")
            if mnemonic == "udivx":
                writeback = (ops[2], left // right)
            else:
                writeback = (ops[2], int(self.signed32(left) / self.signed32(right)) & 0xFFFFFFFF)
        elif mnemonic in ("taddcc", "tsubcc"):
            left, right = self.operand(cpu, ops[0]), self.operand(cpu, ops[1])
            result = left + right if mnemonic == "taddcc" else left - right
            tagged = (left & 3) or (right & 3)
            if mnemonic == "taddcc":
                result32 = self.set_icc_add(cpu, left, right, result)
            else:
                result32 = self.set_icc_sub(cpu, left, right, result)
            if tagged:
                cpu.set_flag("V", 1)
            writeback = (ops[2], result32)
        elif mnemonic in ("fadds", "fsubs", "fmuls", "fdivs", "fabss", "fnegs", "fmovs",
                          "faddd", "fsubd", "fmuld", "fdivd", "fabsd", "fnegd", "fmovd"):
            self.float_op(cpu, mnemonic, ops)
        elif mnemonic == "cas":
            address = self.address(cpu, ops[0])
            current = cpu.memory.read(address, 4)
            if current == self.read_reg(cpu, ops[1]):
                cpu.memory.write(address, 4, self.read_reg(cpu, ops[2]))
            self.write_reg(cpu, ops[2], current)
        elif mnemonic in ("umul", "smul", "udiv", "sdiv", "umulcc", "smulcc", "udivcc", "sdivcc"):
            left, right = self.operand(cpu, ops[0]), self.operand(cpu, ops[1])
            if mnemonic.startswith("umul"):
                product = left * right
                result = product & 0xFFFFFFFF
                cpu.y = product >> 32
            elif mnemonic.startswith("smul"):
                product = self.signed32(left) * self.signed32(right)
                result = product & 0xFFFFFFFF
                cpu.y = (product >> 32) & 0xFFFFFFFF
            else:
                if right == 0:
                    raise ValueError("division by zero")
                if mnemonic.startswith("udiv"):
                    result = ((cpu.y << 32) | left) // right
                else:
                    dividend = self.signed32(cpu.y) << 32 | left
                    divisor = self.signed32(right)
                    result = int(dividend / divisor)  # toward zero
                if result > 0xFFFFFFFF or result < -0x80000000:
                    result = 0x7FFFFFFF if result > 0 else 0x80000000
                result &= 0xFFFFFFFF
            if mnemonic.endswith("cc"):
                self.set_icc_logic(cpu, result)
                if mnemonic.startswith(("udiv", "sdiv")):
                    cpu.set_flag("V", 0)
            writeback = (ops[2], result)
        elif mnemonic.rstrip("a") in ("ld", "ldub", "ldsb", "lduh", "ldsh", "ldsw", "ldd", "ldx",
                                      "stb", "sth", "st", "std", "stx", "ldstub", "swap") or mnemonic in (
                "lda", "lduba", "ldsba", "lduha", "ldsha", "ldswa", "ldda", "ldxa",
                "stba", "stha", "sta", "stda", "stxa", "ldstuba", "swapa"):
            return self.memory_op(cpu, mnemonic, ops, nxt, program, labels, delay)
        elif mnemonic in SPARC_COND or mnemonic in ("b" + name for name in SPARC_COND) or mnemonic == "ba":
            cond = "a" if mnemonic in ("b", "ba") else mnemonic[1:] if mnemonic.startswith("b") else mnemonic
            if mnemonic == "bn":
                cond = "n"
            taken = SPARC_COND[cond](cpu)
            target = self.target(labels, ops[0])
            return self.delayed(cpu, program, labels, nxt, target if taken else nxt, annul, taken)
        elif mnemonic.startswith("br"):
            value = self.read_reg(cpu, ops[0])
            signed = self.signed32(value)
            tests = {"brz": value == 0, "brlez": signed <= 0, "brlz": signed < 0,
                     "brnz": value != 0, "brgz": signed > 0, "brgez": signed >= 0}
            if mnemonic not in tests:
                raise ValueError(f"the SPARC evaluator does not implement {text!r}")
            taken = tests[mnemonic]
            target = self.target(labels, ops[1])
            return self.delayed(cpu, program, labels, nxt, target if taken else nxt, annul, taken)
        elif mnemonic == "call":
            self.write_reg(cpu, "o7", CODE + 4 * index)
            return self.delayed(cpu, program, labels, nxt, self.target(labels, ops[0]), False, True)
        elif mnemonic == "jmp":
            target_text = ops[0].strip("[]")
            if target_text in labels:
                target = labels[target_text]
            else:
                raise ValueError("jmp in an example jumps to a label")
            return self.delayed(cpu, program, labels, nxt, target, False, True)
        elif mnemonic == "jmpl":
            target_text = ops[0]
            self.write_reg(cpu, ops[1], CODE + 4 * index)
            if target_text in labels:
                target = labels[target_text]
            else:
                raise ValueError("jmpl in an example jumps to a label")
            return self.delayed(cpu, program, labels, nxt, target, False, True)
        elif mnemonic in ("ret", "retl"):
            link = "i7" if mnemonic == "ret" else "o7"
            # The return address is the instruction index saved by call/jmpl, plus 8 bytes.
            saved = self.read_reg(cpu, link)
            target = (saved - CODE) // 4 + 2
            return self.delayed(cpu, program, labels, nxt, target, False, True)
        elif mnemonic == "save":
            left, right = self.operand(cpu, ops[0]), self.operand(cpu, ops[1])
            cpu.cwp = (cpu.cwp - 1) % 8
            self.write_reg(cpu, ops[2], (left + right) & 0xFFFFFFFF)
        elif mnemonic == "restore":
            left, right = self.operand(cpu, ops[0]), self.operand(cpu, ops[1])
            result = (left + right) & 0xFFFFFFFF
            cpu.cwp = (cpu.cwp + 1) % 8
            self.write_reg(cpu, ops[2], result)
        elif mnemonic == "cmp":
            left, right = self.operand(cpu, ops[0]), self.operand(cpu, ops[1])
            self.set_icc_sub(cpu, left, right, left - right)
        else:
            raise ValueError(f"the SPARC evaluator does not implement {text!r}")

        if writeback:
            self.write_reg(cpu, writeback[0], writeback[1])
        if delay:
            return nxt
        return nxt

    def float_op(self, cpu, mnemonic, ops):
        wide = mnemonic.endswith("d")
        def bits(name):
            index = int(name.lstrip("%")[1:])
            if not wide:
                return cpu.f[index]
            return (cpu.f[index] << 32) | cpu.f[index + 1]
        def put(name, value):
            index = int(name.lstrip("%")[1:])
            if wide:
                cpu.f[index] = (value >> 32) & 0xFFFFFFFF
                cpu.f[index + 1] = value & 0xFFFFFFFF
            else:
                cpu.f[index] = value & 0xFFFFFFFF
        def number(value):
            return struct.unpack(">d" if wide else ">f", value.to_bytes(8 if wide else 4, "big"))[0]
        def pack(value):
            return int.from_bytes(struct.pack(">d" if wide else ">f", value), "big")
        dest = ops[-1]
        if mnemonic in ("fmovs", "fmovd"):
            put(dest, bits(ops[0]))
            return
        if mnemonic in ("fabss", "fabsd"):
            put(dest, pack(abs(number(bits(ops[0])))))
            return
        if mnemonic in ("fnegs", "fnegd"):
            put(dest, pack(-number(bits(ops[0]))))
            return
        left, right = number(bits(ops[0])), number(bits(ops[1]))
        result = {"fadds": left + right, "faddd": left + right, "fsubs": left - right, "fsubd": left - right,
                  "fmuls": left * right, "fmuld": left * right, "fdivs": left / right, "fdivd": left / right}[mnemonic]
        put(dest, pack(result))

    def memory_op(self, cpu, mnemonic, ops, nxt, program, labels, delay):
        plain = mnemonic[:-1] if mnemonic.endswith("a") and mnemonic not in ("lda",) else mnemonic
        if mnemonic == "lda":
            plain = "ld"
        elif mnemonic.endswith("a") and mnemonic not in ("ldda", "ldxa", "stwa"):
            plain = mnemonic[:-1]
        if mnemonic == "ldda":
            plain = "ldd"
        if mnemonic == "ldxa":
            plain = "ldx"
        if mnemonic == "stda":
            plain = "std"
        if mnemonic == "stxa":
            plain = "stx"
        if mnemonic == "ldstuba":
            plain = "ldstub"
        if mnemonic == "swapa":
            plain = "swap"
        mnemonic = plain
        if mnemonic.startswith("ld") or mnemonic in ("ldstub", "swap"):
            address = self.address(cpu, ops[0])
            width = {"ld": 4, "ldx": 8, "ldd": 8, "ldub": 1, "ldsb": 1, "lduh": 2, "ldsh": 2,
                     "ldsw": 4, "ldstub": 1, "swap": 4}[mnemonic]
            value = cpu.memory.read(address, width)
            if mnemonic == "ldsb":
                value = self.signed_n(value, 1) & 0xFFFFFFFF
            elif mnemonic == "ldsh":
                value = self.signed_n(value, 2) & 0xFFFFFFFF
            elif mnemonic == "ldsw":
                value = self.signed_n(value, 4) & 0xFFFFFFFFFFFFFFFF
            if mnemonic == "ldd":
                self.write_reg(cpu, ops[1], value >> 32)
                even = self.number(ops[1])
                self.write_reg_index(cpu, even + 1, value & 0xFFFFFFFF)
            elif mnemonic == "ldstub":
                self.write_reg(cpu, ops[1], value)
                cpu.memory.write(address, 1, 0xFF)
            elif mnemonic == "swap":
                held = self.read_reg(cpu, ops[1])
                cpu.memory.write(address, 4, held)
                self.write_reg(cpu, ops[1], value)
            else:
                self.write_reg(cpu, ops[1], value)
        else:
            width = {"stb": 1, "sth": 2, "st": 4, "std": 8, "stx": 8}[mnemonic]
            address = self.address(cpu, ops[1])
            if mnemonic == "std":
                even = self.number(ops[0])
                value = (self.read_reg_index(cpu, even) << 32) | self.read_reg_index(cpu, even + 1)
            else:
                value = self.read_reg(cpu, ops[0])
            cpu.memory.write(address, width, value)
        return nxt

    def delayed(self, cpu, program, labels, slot, target, annul, taken):
        # The annul bit drops the delay instruction when a conditional branch
        # is not taken, and when an unconditional branch is taken.
        skip = annul and (not taken or self.unconditional(program, slot - 1))
        if not skip and slot < len(program):
            landed = self.execute(cpu, program, labels, slot, delay=False)
            if landed != slot + 1:
                return landed
        return target

    @staticmethod
    def unconditional(program, index):
        head = program[index].replace(",", " ").split()[0].lower()
        return head in ("ba", "b", "bn", "cba", "cbn", "call")

    def write_reg_index(self, cpu, index, value):
        names = [f"g{index}", f"o{index - 8}", f"l{index - 16}", f"i{index - 24}"]
        self.write_reg(cpu, names[index // 8], value)

    def read_reg_index(self, cpu, index):
        names = [f"g{index}", f"o{index - 8}", f"l{index - 16}", f"i{index - 24}"]
        return self.read_reg(cpu, names[index // 8])

    @staticmethod
    def signed32(value):
        return value - 0x100000000 if value & 0x80000000 else value

    @staticmethod
    def signed_n(value, width):
        bit = 1 << (8 * width - 1)
        return value - (bit << 1) if value & bit else value

    @staticmethod
    def target(labels, name):
        if name not in labels:
            raise ValueError(f"unknown label {name!r}")
        return labels[name]


# --------------------------------------------------------------------------
# Xtensa
# --------------------------------------------------------------------------

class XtensaCpu:
    def __init__(self):
        self.a = [0] * 16
        self.f = [0] * 16
        self.sar = 0


class XtensaRunner(CpuRunner):
    """Little-endian Xtensa integer core, the ESP32 byte order. `.n` forms do
    the same operation as the wide mnemonic. Floating-point and the privileged
    instructions are outside the evaluator."""
    family = "xtensa"

    def fresh(self):
        return XtensaCpu()

    def load(self, cpu, name, value):
        if name == "sar":
            cpu.sar = value & 63
            return
        if re.fullmatch(r"f(\d|1[0-5])", name):
            cpu.f[int(name[1:])] = value & 0xFFFFFFFF
            return
        cpu.a[self.reg(name)] = value & 0xFFFFFFFF

    def read(self, cpu, name):
        if name == "sar":
            return cpu.sar
        if re.fullmatch(r"f(\d|1[0-5])", name):
            return cpu.f[int(name[1:])]
        return cpu.a[self.reg(name)]

    @staticmethod
    def reg(name):
        match = re.fullmatch(r"a(\d|1[0-5])", name.lower())
        if not match:
            raise ValueError(f"unknown Xtensa register {name!r}")
        return int(match.group(1))

    @staticmethod
    def signed(value):
        return value - 0x100000000 if value & 0x80000000 else value

    def step(self, cpu, program, labels, index):
        text = program[index]
        mnemonic, _, rest = text.partition(" ")
        mnemonic = mnemonic.lower()
        wide = mnemonic[:-2] if mnemonic.endswith(".n") else mnemonic
        ops = split_operands(rest) if rest else []
        nxt = index + 1

        if wide == "nop" or mnemonic in ("nop.n",):
            return nxt
        if wide == "mov" or mnemonic == "mov.n":
            cpu.a[self.reg(ops[0])] = cpu.a[self.reg(ops[1])]
            return nxt
        if wide == "movi":
            cpu.a[self.reg(ops[0])] = immediate(ops[1]) & 0xFFFFFFFF
            return nxt
        if wide in ("add.s", "sub.s", "mul.s", "abs.s", "neg.s", "mov.s"):
            def number(index):
                return struct.unpack("<f", cpu.f[index].to_bytes(4, "little"))[0]
            def pack(value):
                return int.from_bytes(struct.pack("<f", value), "little")
            dest = int(ops[0][1:])
            if wide == "mov.s":
                cpu.f[dest] = cpu.f[int(ops[1][1:])]
            elif wide == "abs.s":
                cpu.f[dest] = pack(abs(number(int(ops[1][1:]))))
            elif wide == "neg.s":
                cpu.f[dest] = pack(-number(int(ops[1][1:])))
            else:
                left, right = number(int(ops[1][1:])), number(int(ops[2][1:]))
                cpu.f[dest] = pack({"add.s": left + right, "sub.s": left - right, "mul.s": left * right}[wide])
            return nxt
        if wide in ("add", "addi", "addmi", "addx2", "addx4", "addx8", "sub", "subx2", "subx4", "subx8",
                    "and", "or", "xor"):
            dst = self.reg(ops[0])
            left = cpu.a[self.reg(ops[1])]
            if wide in ("addi", "addmi"):
                right = immediate(ops[2]) & 0xFFFFFFFF
                cpu.a[dst] = (left + right) & 0xFFFFFFFF
                return nxt
            right = cpu.a[self.reg(ops[2])]
            if wide == "add":
                result = left + right
            elif wide.startswith("addx") or wide.startswith("subx"):
                # addx2/4/8 and subx2/4/8: the digit is the multiplier, a shift of 1, 2 or 3.
                shift = {2: 1, 4: 2, 8: 3}[int(wide[-1])]
                scaled = left << shift
                result = scaled + right if wide.startswith("addx") else scaled - right
            elif wide == "sub":
                result = left - right
            elif wide == "and":
                result = left & right
            elif wide == "or":
                result = left | right
            else:
                result = left ^ right
            cpu.a[dst] = result & 0xFFFFFFFF
            return nxt
        if wide in ("neg", "abs"):
            value = cpu.a[self.reg(ops[1])]
            signed = self.signed(value)
            cpu.a[self.reg(ops[0])] = ((-signed) if wide == "neg" else abs(signed)) & 0xFFFFFFFF
            return nxt
        if wide == "extui":
            shift, mask = immediate(ops[2]), immediate(ops[3])
            cpu.a[self.reg(ops[0])] = (cpu.a[self.reg(ops[1])] >> shift) & ((1 << mask) - 1)
            return nxt
        if wide == "sext":
            bits = immediate(ops[2]) + 1
            value = cpu.a[self.reg(ops[1])] & ((1 << bits) - 1)
            sign = 1 << (bits - 1)
            cpu.a[self.reg(ops[0])] = (value - (1 << bits) if value & sign else value) & 0xFFFFFFFF
            return nxt
        if wide in ("slli", "srli", "srai"):
            value = cpu.a[self.reg(ops[1])]
            shift = immediate(ops[2])
            if wide == "slli":
                result = value << shift
            elif wide == "srli":
                result = value >> shift
            else:
                result = self.signed(value) >> shift
            cpu.a[self.reg(ops[0])] = result & 0xFFFFFFFF
            return nxt
        if wide in ("sll", "srl", "sra", "src"):
            shift = cpu.sar & 31
            if wide == "src":
                pair = (cpu.a[self.reg(ops[1])] << 32) | cpu.a[self.reg(ops[2])]
                cpu.a[self.reg(ops[0])] = (pair >> (cpu.sar & 63)) & 0xFFFFFFFF
                return nxt
            value = cpu.a[self.reg(ops[1])]
            if wide == "sll":
                result = value << ((32 - (cpu.sar & 31)) & 31)
            elif wide == "srl":
                result = value >> shift
            else:
                result = self.signed(value) >> shift
            cpu.a[self.reg(ops[0])] = result & 0xFFFFFFFF
            return nxt
        if wide == "ssai":
            cpu.sar = immediate(ops[0]) & 31
            return nxt
        if wide == "ssl":
            cpu.sar = (32 - (cpu.a[self.reg(ops[0])] & 31)) & 63
            return nxt
        if wide == "ssr":
            cpu.sar = cpu.a[self.reg(ops[0])] & 31
            return nxt
        if wide in ("mull", "mul16s", "mul16u", "mulsh", "muluh"):
            left, right = cpu.a[self.reg(ops[1])], cpu.a[self.reg(ops[2])]
            if wide == "mul16s":
                product = self.signed_n(left, 2) * self.signed_n(right, 2)
            elif wide == "mul16u":
                product = (left & 0xFFFF) * (right & 0xFFFF)
            elif wide == "mulsh":
                product = (self.signed(left) * self.signed(right)) >> 32
            elif wide == "muluh":
                product = (left * right) >> 32
            else:
                product = left * right
            cpu.a[self.reg(ops[0])] = product & 0xFFFFFFFF
            return nxt
        if wide in ("quos", "quou", "rems", "remu"):
            left, right = cpu.a[self.reg(ops[1])], cpu.a[self.reg(ops[2])]
            if right == 0:
                raise ValueError("division by zero")
            if wide in ("quos", "rems"):
                quotient = int(self.signed(left) / self.signed(right))
                remainder = self.signed(left) - quotient * self.signed(right)
                cpu.a[self.reg(ops[0])] = (quotient if wide == "quos" else remainder) & 0xFFFFFFFF
            else:
                quotient, remainder = divmod(left, right)
                cpu.a[self.reg(ops[0])] = quotient if wide == "quou" else remainder
            return nxt
        if wide in ("min", "max", "minu", "maxu"):
            left, right = cpu.a[self.reg(ops[1])], cpu.a[self.reg(ops[2])]
            if wide.endswith("u"):
                chosen = min(left, right) if wide.startswith("min") else max(left, right)
            else:
                chosen = min(self.signed(left), self.signed(right)) if wide == "min" else max(self.signed(left), self.signed(right))
            cpu.a[self.reg(ops[0])] = chosen & 0xFFFFFFFF
            return nxt
        if wide in ("moveqz", "movnez", "movltz", "movgez"):
            test = cpu.a[self.reg(ops[2])]
            take = {"moveqz": test == 0, "movnez": test != 0,
                    "movltz": self.signed(test) < 0, "movgez": self.signed(test) >= 0}[wide]
            if take:
                cpu.a[self.reg(ops[0])] = cpu.a[self.reg(ops[1])]
            return nxt
        if wide in ("l32i", "l16ui", "l16si", "l8ui", "s32i", "s16i", "s8i"):
            width = {"l32i": 4, "s32i": 4, "l16ui": 2, "l16si": 2, "s16i": 2, "l8ui": 1, "s8i": 1}[wide]
            address = (cpu.a[self.reg(ops[1])] + immediate(ops[2])) & 0xFFFFFFFF
            if wide.startswith("l"):
                value = cpu.memory.read(address, width)
                if wide == "l16si":
                    value = self.signed_n(value, 2) & 0xFFFFFFFF
                cpu.a[self.reg(ops[0])] = value
            else:
                cpu.memory.write(address, width, cpu.a[self.reg(ops[0])])
            return nxt
        if wide in ("beq", "bne", "blt", "bge", "bltu", "bgeu", "beqi", "bnei", "blti", "bgei",
                    "bltui", "bgeui", "beqz", "bnez", "bltz", "bgez", "ball", "bany", "bnall",
                    "bnone", "bbc", "bbs", "bbci", "bbsi"):
            if self.branch(cpu, wide, ops):
                return self.target(labels, ops[-1])
            return nxt
        if wide in ("j",):
            return self.target(labels, ops[0])
        if wide == "call0":
            cpu.a[0] = nxt
            return self.target(labels, ops[0])
        if wide in ("ret",):
            return cpu.a[0]
        if wide == "ssa8l":
            cpu.sar = (cpu.a[self.reg(ops[0])] & 3) * 8
            return nxt
        if wide == "l32r":
            cpu.a[self.reg(ops[0])] = cpu.memory.read(immediate(ops[1]), 4)
            return nxt
        if wide in ("jx",):
            raise ValueError("jx needs a code address the example does not name")
        if wide == "nsa":
            value = cpu.a[self.reg(ops[1])]
            signed = self.signed(value)
            count = 0
            if signed >= 0:
                while count < 31 and ((value << count) & 0x40000000) == 0:
                    count += 1
            else:
                while count < 31 and ((value << count) & 0x40000000) != 0:
                    count += 1
            cpu.a[self.reg(ops[0])] = count
            return nxt
        if wide == "nsau":
            value = cpu.a[self.reg(ops[1])]
            cpu.a[self.reg(ops[0])] = 32 if value == 0 else 32 - value.bit_length()
            return nxt
        raise ValueError(f"the Xtensa evaluator does not implement {text!r}")

    def branch(self, cpu, wide, ops):
        if wide in ("beqz", "bnez", "bltz", "bgez"):
            value = cpu.a[self.reg(ops[0])]
            return {"beqz": value == 0, "bnez": value != 0,
                    "bltz": self.signed(value) < 0, "bgez": self.signed(value) >= 0}[wide]
        left = cpu.a[self.reg(ops[0])]
        if wide in ("beqi", "bnei", "blti", "bgei", "bltui", "bgeui", "bbci", "bbsi"):
            right = immediate(ops[1])
        elif wide in ("ball", "bany", "bnall", "bnone", "bbc", "bbs", "beq", "bne", "blt", "bge", "bltu", "bgeu"):
            right = cpu.a[self.reg(ops[1])]
        else:
            right = 0
        if wide in ("beq", "beqi"):
            return left == (right & 0xFFFFFFFF)
        if wide in ("bne", "bnei"):
            return left != (right & 0xFFFFFFFF)
        if wide in ("blt", "blti"):
            return self.signed(left) < self.signed(right & 0xFFFFFFFF)
        if wide in ("bge", "bgei"):
            return self.signed(left) >= self.signed(right & 0xFFFFFFFF)
        if wide in ("bltu", "bltui"):
            return left < (right & 0xFFFFFFFF)
        if wide in ("bgeu", "bgeui"):
            return left >= (right & 0xFFFFFFFF)
        if wide == "ball":
            return (left & right) == right
        if wide == "bnall":
            return (left & right) != right
        if wide == "bany":
            return (left & right) != 0
        if wide == "bnone":
            return (left & right) == 0
        bit = right & 31
        if wide in ("bbc", "bbci"):
            return ((left >> bit) & 1) == 0
        return ((left >> bit) & 1) == 1

    @staticmethod
    def signed_n(value, width):
        bit = 1 << (8 * width - 1)
        value &= (bit << 1) - 1
        return value - (bit << 1) if value & bit else value

    @staticmethod
    def target(labels, name):
        if name not in labels:
            raise ValueError(f"unknown label {name!r}")
        return labels[name]


try:
    import isa_help_cpu_more  # noqa: F401  - extends the four runners
except ImportError:
    from scripts import isa_help_cpu_more  # noqa: F401

RUNNERS = {
    "avr": AvrRunner(),
    "m68k": M68kRunner(),
    "sparc": SparcRunner(),
    "xtensa": XtensaRunner(),
}
