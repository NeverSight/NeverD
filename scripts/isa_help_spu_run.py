"""Reference evaluator for Cell SPU instruction-reference examples.

The examples run against SPU ISA v1.2: 128-bit registers, big-endian
quadword memory, and a local store whose addresses wrap at 18 bits.
"""
from __future__ import annotations

import math
import re
import struct

LIMIT = 4096
CODE = 0x401000
MASK128 = (1 << 128) - 1
MASK32 = 0xFFFFFFFF
MASK16 = 0xFFFF
LS_MASK = (1 << 18) - 1


def _help():
    try:
        import isa_help as module
    except ImportError:
        from scripts import isa_help as module
    return module


def _cpu():
    try:
        from isa_help_cpu_run import Memory, parse_program, split_operands
    except ImportError:
        from scripts.isa_help_cpu_run import Memory, parse_program, split_operands
    return Memory, parse_program, split_operands


def words(value):
    return [((value >> (96 - 32 * i)) & MASK32) for i in range(4)]


def pack_words(lanes):
    out = 0
    for i, lane in enumerate(lanes):
        out |= (lane & MASK32) << (96 - 32 * i)
    return out


def halves(value):
    return [((value >> (112 - 16 * i)) & MASK16) for i in range(8)]


def pack_halves(lanes):
    out = 0
    for i, lane in enumerate(lanes):
        out |= (lane & MASK16) << (112 - 16 * i)
    return out


def bytes_of(value):
    return list(value.to_bytes(16, "big"))


def pack_bytes(lanes):
    return int.from_bytes(bytes(lane & 0xFF for lane in lanes), "big")


def signed(value, bits):
    value &= (1 << bits) - 1
    sign = 1 << (bits - 1)
    return value - (1 << bits) if value & sign else value


def sext16(value):
    return signed(value, 16) & MASK32


class SpuCpu:
    def __init__(self):
        self.r = [0] * 128
        self.ch = [0] * 128
        self.chcnt = [0] * 128
        self.sp = [0] * 128
        self.fpscr = 0
        self.srr0 = 0
        self.pc = CODE
        self.memory = None


class SpuRunner:
    family = "spu"
    endian = "big"
    memory_width = 16

    def format_register(self, name, value):
        if name.startswith("chcnt"):
            return f"0x{value:x}"
        return f"0x{value:032x}"

    def fresh(self):
        return SpuCpu()

    def load(self, cpu, name, value):
        kind, index = self.name(name)
        if kind == "r":
            cpu.r[index] = value & MASK128
        elif kind == "ch":
            cpu.ch[index] = value & MASK128
        elif kind == "chcnt":
            cpu.chcnt[index] = value & MASK32
        elif kind == "sp":
            cpu.sp[index] = value & MASK128
        elif kind == "fpscr":
            cpu.fpscr = value & MASK128
        elif kind == "srr0":
            cpu.srr0 = value & MASK32
        else:
            raise ValueError(f"unknown SPU name {name!r}")

    def read(self, cpu, name):
        kind, index = self.name(name)
        return {
            "r": cpu.r[index] if kind == "r" else 0,
            "ch": cpu.ch[index] if kind == "ch" else 0,
            "chcnt": cpu.chcnt[index] if kind == "chcnt" else 0,
            "sp": cpu.sp[index] if kind == "sp" else 0,
            "fpscr": cpu.fpscr,
            "srr0": cpu.srr0,
        }[kind]

    @staticmethod
    def name(text):
        text = text.lower()
        if text == "fpscr":
            return "fpscr", 0
        if text == "srr0":
            return "srr0", 0
        match = re.fullmatch(r"(r|chcnt|ch|sp)(\d+)", text)
        if not match:
            raise ValueError(f"unknown SPU name {text!r}")
        kind, index = match.group(1), int(match.group(2))
        limit = 128
        if index >= limit:
            raise ValueError(f"unknown SPU name {text!r}")
        return kind, index

    def run(self, example):
        help_module = _help()
        Memory, parse_program, _ = _cpu()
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
        cpu.pc = CODE
        while 0 <= index < len(program):
            steps += 1
            if steps > LIMIT:
                raise ValueError("the example did not finish")
            index = self.step(cpu, program, labels, index)
            cpu.pc = CODE + index * 4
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

    def step(self, cpu, program, labels, index):
        _, _, split_operands = _cpu()
        text = program[index]
        mnemonic, _, rest = text.partition(" ")
        mnemonic = mnemonic.lower()
        for suffix in ("e", "d"):
            if mnemonic.endswith(suffix) and mnemonic[:-1] in (
                    "bi", "biz", "binz", "bihz", "bihnz", "bisl", "bisled", "iret"):
                mnemonic = mnemonic[:-1]
                break
        if mnemonic == "hbrp":
            mnemonic = "hbr"
        if mnemonic == "syncc":
            mnemonic = "sync"
        ops = split_operands(rest) if rest else []
        return self.apply(cpu, mnemonic, ops, labels, index, index + 1)

    def apply(self, cpu, mnemonic, ops, labels, index, nxt):
        r = cpu.r

        def R(pos):
            return self.reg(ops[pos])

        if mnemonic in ("nop", "lnop", "hbr", "hbra", "hbrr", "sync", "dsync"):
            return nxt
        return self.exec_op(cpu, mnemonic, ops, labels, index, nxt)

    def exec_op(self, cpu, mnemonic, ops, labels, index, nxt):
        r = cpu.r

        def R(pos):
            return self.reg(ops[pos])

        def W(pos):
            return words(r[R(pos)])

        def each_word(fn):
            r[R(0)] = pack_words([fn(i) & MASK32 for i in range(4)])

        def each_half(fn):
            r[R(0)] = pack_halves([fn(i) & MASK16 for i in range(8)])

        def each_byte(fn):
            r[R(0)] = pack_bytes([fn(i) & 0xFF for i in range(16)])

        if mnemonic == "a":
            each_word(lambda i: W(1)[i] + W(2)[i]); return nxt
        if mnemonic == "ah":
            each_half(lambda i: halves(r[R(1)])[i] + halves(r[R(2)])[i]); return nxt
        if mnemonic == "sf":
            each_word(lambda i: W(2)[i] - W(1)[i]); return nxt
        if mnemonic == "sfh":
            each_half(lambda i: halves(r[R(2)])[i] - halves(r[R(1)])[i]); return nxt
        if mnemonic == "ai":
            t = self.imm(ops[2]) & MASK32
            each_word(lambda i: W(1)[i] + t); return nxt
        if mnemonic == "ahi":
            t = self.imm(ops[2]) & MASK16
            each_half(lambda i: halves(r[R(1)])[i] + t); return nxt
        if mnemonic == "sfi":
            t = self.imm(ops[2]) & MASK32
            each_word(lambda i: t - W(1)[i]); return nxt
        if mnemonic == "sfhi":
            t = self.imm(ops[2]) & MASK16
            each_half(lambda i: t - halves(r[R(1)])[i]); return nxt
        if mnemonic == "and":
            r[R(0)] = r[R(1)] & r[R(2)]; return nxt
        if mnemonic == "andc":
            r[R(0)] = r[R(1)] & (~r[R(2)] & MASK128); return nxt
        if mnemonic == "or":
            r[R(0)] = r[R(1)] | r[R(2)]; return nxt
        if mnemonic == "xor":
            r[R(0)] = r[R(1)] ^ r[R(2)]; return nxt
        if mnemonic == "nand":
            r[R(0)] = (~(r[R(1)] & r[R(2)])) & MASK128; return nxt
        if mnemonic == "nor":
            r[R(0)] = (~(r[R(1)] | r[R(2)])) & MASK128; return nxt
        if mnemonic == "eqv":
            r[R(0)] = (~(r[R(1)] ^ r[R(2)])) & MASK128; return nxt
        if mnemonic == "orc":
            r[R(0)] = r[R(1)] | ((~r[R(2)]) & MASK128); return nxt
        if mnemonic in ("andi", "andhi", "andbi", "ori", "orhi", "orbi", "xori", "xorhi", "xorbi"):
            return self.logic_imm(cpu, mnemonic, ops, nxt)
        if mnemonic == "cg":
            each_word(lambda i: 1 if W(1)[i] + W(2)[i] > MASK32 else 0); return nxt
        if mnemonic == "bg":
            each_word(lambda i: 1 if W(1)[i] <= W(2)[i] else 0); return nxt
        if mnemonic == "addx":
            each_word(lambda i: W(1)[i] + W(2)[i] + (W(0)[i] & 1)); return nxt
        if mnemonic == "sfx":
            each_word(lambda i: W(2)[i] + ((~W(1)[i]) & MASK32) + (W(0)[i] & 1)); return nxt
        if mnemonic == "cgx":
            each_word(lambda i: 1 if W(1)[i] + W(2)[i] + (W(0)[i] & 1) > MASK32 else 0); return nxt
        if mnemonic == "bgx":
            each_word(lambda i: 1 if W(2)[i] + ((~W(1)[i]) & MASK32) + (W(0)[i] & 1) > MASK32 else 0); return nxt
        if mnemonic in ("ceq", "cgt", "clgt", "ceqi", "cgti", "clgti"):
            return self.cmp_word(cpu, mnemonic, ops, nxt)
        if mnemonic in ("ceqh", "cgth", "clgth", "ceqhi", "cgthi", "clgthi"):
            return self.cmp_half(cpu, mnemonic, ops, nxt)
        if mnemonic in ("ceqb", "cgtb", "clgtb", "ceqbi", "cgtbi", "clgtbi"):
            return self.cmp_byte(cpu, mnemonic, ops, nxt)
        if mnemonic in ("mpy", "mpyu", "mpyi", "mpyui", "mpyh", "mpyhh", "mpyhhu", "mpys"):
            return self.mul(cpu, mnemonic, ops, nxt)
        if mnemonic == "mpya":
            ra, rb, rc = halves_right_words(r[R(1)]), halves_right_words(r[R(2)]), words(r[R(3)])
            r[R(0)] = pack_words([(signed(ra[i], 16) * signed(rb[i], 16) + rc[i]) & MASK32 for i in range(4)])
            return nxt
        if mnemonic in ("mpyhha", "mpyhhau"):
            signed_mul = mnemonic == "mpyhha"
            out = []
            for i in range(4):
                left = words(r[R(1)])[i] >> 16
                right = words(r[R(2)])[i] >> 16
                prod = (signed(left, 16) * signed(right, 16)) if signed_mul else (left * right)
                out.append((prod + words(r[R(0)])[i]) & MASK32)
            r[R(0)] = pack_words(out)
            return nxt
        if mnemonic == "absdb":
            each_byte(lambda i: abs(bytes_of(r[R(1)])[i] - bytes_of(r[R(2)])[i])); return nxt
        if mnemonic == "avgb":
            each_byte(lambda i: (bytes_of(r[R(1)])[i] + bytes_of(r[R(2)])[i] + 1) >> 1); return nxt
        if mnemonic == "sumb":
            out = []
            ba, bb = bytes_of(r[R(1)]), bytes_of(r[R(2)])
            for i in range(4):
                out.append(sum(bb[i * 4:i * 4 + 4]))
                out.append(sum(ba[i * 4:i * 4 + 4]))
            r[R(0)] = pack_halves(out)
            return nxt
        if mnemonic in ("shl", "shli", "rot", "roti", "rotm", "rotmi", "rotma", "rotmai"):
            return self.shift_word(cpu, mnemonic, ops, nxt)
        if mnemonic in ("shlh", "shlhi", "roth", "rothi", "rothm", "rothmi", "rotmah", "rotmahi"):
            return self.shift_half(cpu, mnemonic, ops, nxt)
        if mnemonic.startswith("shlq") or mnemonic.startswith("rotq"):
            return self.shift_quad(cpu, mnemonic, ops, nxt)
        if mnemonic in ("clz", "cntb", "xsbh", "xshw", "xswd", "orx", "gb", "gbh", "gbb",
                        "fsm", "fsmh", "fsmb"):
            return self.unary(cpu, mnemonic, ops, nxt)
        if mnemonic == "selb":
            r[R(0)] = (r[R(2)] & r[R(3)]) | (r[R(1)] & ((~r[R(3)]) & MASK128)); return nxt
        if mnemonic == "shufb":
            r[R(0)] = self.shufb(r[R(1)], r[R(2)], r[R(3)]); return nxt
        if mnemonic in ("lqd", "lqx", "lqa", "lqr", "stqd", "stqx", "stqa", "stqr"):
            return self.memory_op(cpu, mnemonic, ops, labels, nxt)
        if mnemonic in ("cbd", "cbx", "chd", "chx", "cwd", "cwx", "cdd", "cdx"):
            return self.controls(cpu, mnemonic, ops, nxt)
        if mnemonic in ("br", "bra", "brsl", "brasl", "brz", "brnz", "brhz", "brhnz",
                        "bi", "bisl", "biz", "binz", "bihz", "bihnz", "iret"):
            return self.branch(cpu, mnemonic, ops, labels, index, nxt)
        if mnemonic in ("il", "ila", "ilh", "ilhu", "iohl", "fsmbi"):
            return self.step_imm_load(cpu, mnemonic, ops, nxt)
        if mnemonic in ("fa", "fs", "fm", "fma", "fms", "fnms", "dfa", "dfs", "dfm",
                        "dfma", "dfms", "dfnma", "dfnms", "fceq", "fcgt", "fcmeq",
                        "fcmgt", "dfceq", "dfcgt", "dfcmeq", "dfcmgt", "fesd", "frds",
                        "cflts", "cfltu", "csflt", "cuflt", "frest", "frsqest", "fi",
                        "dftsv"):
            return self.float_op(cpu, mnemonic, ops, nxt)
        if mnemonic == "fscrrd":
            r[R(0)] = cpu.fpscr; return nxt
        if mnemonic == "fscrwr":
            cpu.fpscr = r[R(1)]; return nxt
        if mnemonic == "rdch":
            ch = self.channel(ops[1])
            r[R(0)] = cpu.ch[ch]
            if cpu.chcnt[ch]:
                cpu.chcnt[ch] -= 1
            return nxt
        if mnemonic == "wrch":
            ch = self.channel(ops[0])
            cpu.ch[ch] = r[R(1)]
            cpu.chcnt[ch] += 1
            return nxt
        if mnemonic == "rchcnt":
            r[R(0)] = pack_words([cpu.chcnt[self.channel(ops[1])], 0, 0, 0]); return nxt
        if mnemonic == "mfspr":
            r[R(0)] = cpu.sp[self.special(ops[1])]; return nxt
        if mnemonic == "mtspr":
            cpu.sp[self.special(ops[0])] = r[R(1)]; return nxt
        if mnemonic in ("stop", "stopd", "heq", "heqi", "hgt", "hgti", "hlgt", "hlgti", "bisled"):
            raise ValueError(f"{mnemonic} does not complete in the example runner")
        raise ValueError(f"the SPU evaluator does not implement {mnemonic!r}")

    def step_imm_load(self, cpu, mnemonic, ops, nxt):
        r = cpu.r
        dest = self.reg(ops[0])
        if mnemonic == "il":
            value = self.imm(ops[1]) & MASK32
            r[dest] = pack_words([value] * 4)
        elif mnemonic == "ila":
            r[dest] = pack_words([self.imm(ops[1]) & 0x3FFFF] * 4)
        elif mnemonic == "ilh":
            r[dest] = pack_halves([self.imm(ops[1]) & MASK16] * 8)
        elif mnemonic == "ilhu":
            r[dest] = pack_words([((self.imm(ops[1]) & MASK16) << 16)] * 4)
        elif mnemonic == "iohl":
            add = self.imm(ops[1]) & MASK16
            r[dest] = pack_words([lane | add for lane in words(r[dest])])
        else:
            mask = self.imm(ops[1]) & MASK16
            r[dest] = pack_bytes([0xFF if mask & (1 << (15 - i)) else 0 for i in range(16)])
        return nxt

    def logic_imm(self, cpu, mnemonic, ops, nxt):
        r = cpu.r
        dest, src = self.reg(ops[0]), self.reg(ops[1])
        imm = self.imm(ops[2])
        if mnemonic.endswith("bi"):
            fill = pack_bytes([imm & 0xFF] * 16)
        elif mnemonic.endswith("hi"):
            fill = pack_halves([imm & MASK16] * 8)
        else:
            fill = pack_words([imm & MASK32] * 4)
        if mnemonic.startswith("and"):
            r[dest] = r[src] & fill
        elif mnemonic.startswith("or"):
            r[dest] = r[src] | fill
        else:
            r[dest] = r[src] ^ fill
        return nxt

    def cmp_word(self, cpu, mnemonic, ops, nxt):
        left = words(cpu.r[self.reg(ops[1])])
        right = ([self.imm(ops[2]) & MASK32] * 4) if mnemonic.endswith("i") else words(cpu.r[self.reg(ops[2])])
        out = []
        for a, b in zip(left, right):
            if mnemonic.startswith("ceq"):
                hit = a == b
            elif mnemonic.startswith("clgt"):
                hit = a > b
            else:
                hit = signed(a, 32) > signed(b, 32)
            out.append(MASK32 if hit else 0)
        cpu.r[self.reg(ops[0])] = pack_words(out)
        return nxt

    def cmp_half(self, cpu, mnemonic, ops, nxt):
        left = halves(cpu.r[self.reg(ops[1])])
        right = ([self.imm(ops[2]) & MASK16] * 8) if mnemonic.endswith("i") else halves(cpu.r[self.reg(ops[2])])
        out = []
        for a, b in zip(left, right):
            if mnemonic.startswith("ceq"):
                hit = a == b
            elif mnemonic.startswith("clgt"):
                hit = a > b
            else:
                hit = signed(a, 16) > signed(b, 16)
            out.append(MASK16 if hit else 0)
        cpu.r[self.reg(ops[0])] = pack_halves(out)
        return nxt

    def cmp_byte(self, cpu, mnemonic, ops, nxt):
        left = bytes_of(cpu.r[self.reg(ops[1])])
        right = ([self.imm(ops[2]) & 0xFF] * 16) if mnemonic.endswith("i") else bytes_of(cpu.r[self.reg(ops[2])])
        out = []
        for a, b in zip(left, right):
            if mnemonic.startswith("ceq"):
                hit = a == b
            elif mnemonic.startswith("clgt"):
                hit = a > b
            else:
                hit = signed(a, 8) > signed(b, 8)
            out.append(0xFF if hit else 0)
        cpu.r[self.reg(ops[0])] = pack_bytes(out)
        return nxt

    def mul(self, cpu, mnemonic, ops, nxt):
        left, right = words(cpu.r[self.reg(ops[1])]), None
        if mnemonic.endswith("i"):
            imm = self.imm(ops[2])
            right = [imm & MASK32] * 4
        else:
            right = words(cpu.r[self.reg(ops[2])])
        out = []
        for a, b in zip(left, right):
            if mnemonic in ("mpy", "mpyi"):
                out.append((signed(a & MASK16, 16) * signed(b & MASK16, 16)) & MASK32)
            elif mnemonic in ("mpyu", "mpyui"):
                if mnemonic == "mpyui":
                    out.append(((a & MASK16) * (signed(b, 16) & MASK16)) & MASK32)
                else:
                    out.append(((a & MASK16) * (b & MASK16)) & MASK32)
            elif mnemonic == "mpyh":
                out.append((((a >> 16) * (b & MASK16)) << 16) & MASK32)
            elif mnemonic == "mpyhh":
                out.append((signed(a >> 16, 16) * signed(b >> 16, 16)) & MASK32)
            elif mnemonic == "mpyhhu":
                out.append(((a >> 16) * (b >> 16)) & MASK32)
            else:
                out.append((signed(a & MASK16, 16) * signed(b & MASK16, 16) >> 16) & MASK32)
        cpu.r[self.reg(ops[0])] = pack_words(out)
        return nxt

    def shift_word(self, cpu, mnemonic, ops, nxt):
        src = words(cpu.r[self.reg(ops[1])])
        counts = ([self.imm(ops[2])] * 4) if mnemonic.endswith("i") else words(cpu.r[self.reg(ops[2])])
        out = []
        for value, count in zip(src, counts):
            if mnemonic.startswith("shl"):
                sh = count & 0x3F
                out.append(0 if sh >= 32 else (value << sh) & MASK32)
            elif mnemonic.startswith("rotma"):
                sh = (-count) & 0x3F
                if sh >= 32:
                    out.append(MASK32 if signed(value, 32) < 0 else 0)
                else:
                    out.append((signed(value, 32) >> sh) & MASK32)
            elif mnemonic.startswith("rotm"):
                sh = (-count) & 0x3F
                out.append(0 if sh >= 32 else (value >> sh) & MASK32)
            else:
                sh = count & 31
                out.append(((value << sh) | (value >> (32 - sh))) & MASK32 if sh else value)
        cpu.r[self.reg(ops[0])] = pack_words(out)
        return nxt

    def shift_half(self, cpu, mnemonic, ops, nxt):
        src = halves(cpu.r[self.reg(ops[1])])
        if mnemonic.endswith("i"):
            counts = [self.imm(ops[2])] * 8
        else:
            counts = halves(cpu.r[self.reg(ops[2])])
        out = []
        for value, count in zip(src, counts):
            if mnemonic.startswith("shl"):
                sh = count & 0x1F
                out.append(0 if sh >= 16 else (value << sh) & MASK16)
            elif mnemonic.startswith("rotmah"):
                sh = (-count) & 0x1F
                if sh >= 16:
                    out.append(MASK16 if signed(value, 16) < 0 else 0)
                else:
                    out.append((signed(value, 16) >> sh) & MASK16)
            elif mnemonic.startswith("rothm"):
                sh = (-count) & 0x1F
                out.append(0 if sh >= 16 else (value >> sh) & MASK16)
            else:
                sh = count & 15
                out.append(((value << sh) | (value >> (16 - sh))) & MASK16 if sh else value)
        cpu.r[self.reg(ops[0])] = pack_halves(out)
        return nxt

    def shift_quad(self, cpu, mnemonic, ops, nxt):
        src = cpu.r[self.reg(ops[1])]
        if mnemonic in ("shlqbii", "shlqbyi", "rotqbii", "rotqbyi", "rotqmbii", "rotqmbyi"):
            count = self.imm(ops[2])
        else:
            count = words(cpu.r[self.reg(ops[2])])[0]
        if mnemonic in ("shlqbi", "shlqbii"):
            sh = count & 7
            cpu.r[self.reg(ops[0])] = (src << sh) & MASK128
        elif mnemonic in ("shlqby", "shlqbyi", "shlqbybi"):
            sh = ((count >> 3) & 0x1F) if mnemonic.endswith("bi") else (count & 0x1F)
            cpu.r[self.reg(ops[0])] = 0 if sh >= 16 else (src << (8 * sh)) & MASK128
        elif mnemonic in ("rotqbi", "rotqbii"):
            sh = count & 7
            cpu.r[self.reg(ops[0])] = ((src << sh) | (src >> (128 - sh))) & MASK128 if sh else src
        elif mnemonic in ("rotqby", "rotqbyi", "rotqbybi"):
            sh = ((count >> 3) & 0x1F) if mnemonic.endswith("bi") else (count & 0x1F)
            sh %= 16
            cpu.r[self.reg(ops[0])] = ((src << (8 * sh)) | (src >> (128 - 8 * sh))) & MASK128 if sh else src
        elif mnemonic in ("rotqmbi", "rotqmbii"):
            sh = (-count) & 7
            cpu.r[self.reg(ops[0])] = src >> sh
        elif mnemonic in ("rotqmby", "rotqmbyi"):
            sh = (-count) & 0x1F
            cpu.r[self.reg(ops[0])] = 0 if sh >= 16 else (src >> (8 * sh))
        elif mnemonic == "rotqmbybi":
            sh = (-((count >> 3) & 0x1F)) & 0x1F
            cpu.r[self.reg(ops[0])] = 0 if sh >= 16 else (src >> (8 * sh))
        else:
            raise ValueError(mnemonic)
        return nxt

    def unary(self, cpu, mnemonic, ops, nxt):
        src = cpu.r[self.reg(ops[1])]
        dest = self.reg(ops[0])
        if mnemonic == "clz":
            cpu.r[dest] = pack_words([32 if lane == 0 else 32 - lane.bit_length() for lane in words(src)])
        elif mnemonic == "cntb":
            cpu.r[dest] = pack_bytes([bin(b).count("1") for b in bytes_of(src)])
        elif mnemonic == "xsbh":
            cpu.r[dest] = pack_halves([signed(bytes_of(src)[i * 2 + 1], 8) & MASK16 for i in range(8)])
        elif mnemonic == "xshw":
            cpu.r[dest] = pack_words([signed(words(src)[i] & MASK16, 16) & MASK32 for i in range(4)])
        elif mnemonic == "xswd":
            lanes = words(src)
            cpu.r[dest] = pack_words([
                MASK32 if signed(lanes[1], 32) < 0 else 0, lanes[1],
                MASK32 if signed(lanes[3], 32) < 0 else 0, lanes[3]])
        elif mnemonic == "orx":
            cpu.r[dest] = pack_words([words(src)[0] | words(src)[1] | words(src)[2] | words(src)[3], 0, 0, 0])
        elif mnemonic == "gb":
            bits = 0
            for i, lane in enumerate(words(src)):
                bits = (bits << 1) | (lane & 1)
            cpu.r[dest] = pack_words([bits, 0, 0, 0])
        elif mnemonic == "gbh":
            bits = 0
            for lane in halves(src):
                bits = (bits << 1) | (lane & 1)
            cpu.r[dest] = pack_words([bits, 0, 0, 0])
        elif mnemonic == "gbb":
            bits = 0
            for lane in bytes_of(src):
                bits = (bits << 1) | (lane & 1)
            cpu.r[dest] = pack_words([bits, 0, 0, 0])
        elif mnemonic == "fsm":
            sel = words(src)[0] & 0xF
            cpu.r[dest] = pack_words([MASK32 if sel & (1 << (3 - i)) else 0 for i in range(4)])
        elif mnemonic == "fsmh":
            sel = words(src)[0] & 0xFF
            cpu.r[dest] = pack_halves([MASK16 if sel & (1 << (7 - i)) else 0 for i in range(8)])
        else:
            sel = words(src)[0] & MASK16
            cpu.r[dest] = pack_bytes([0xFF if sel & (1 << (15 - i)) else 0 for i in range(16)])
        return nxt

    def shufb(self, ra, rb, rc):
        left, right, ctl = bytes_of(ra), bytes_of(rb), bytes_of(rc)
        out = []
        for byte in ctl:
            if byte & 0xC0 == 0x80:
                out.append(0)
            elif byte & 0xE0 == 0xC0:
                out.append(0xFF)
            elif byte & 0xE0 == 0xE0:
                out.append(0x80)
            elif byte & 0x10:
                out.append(right[byte & 0x0F])
            else:
                out.append(left[byte & 0x0F])
        return pack_bytes(out)

    def memory_op(self, cpu, mnemonic, ops, labels, nxt):
        dest = self.reg(ops[0])
        if mnemonic in ("lqa", "stqa", "lqr", "stqr"):
            address = self.imm(ops[1]) & LS_MASK & ~0xF
        elif mnemonic in ("lqd", "stqd"):
            disp, base = self.disp(ops[1])
            address = (words(cpu.r[base])[0] + disp) & LS_MASK & ~0xF
        else:
            address = (words(cpu.r[self.reg(ops[1])])[0] + words(cpu.r[self.reg(ops[2])])[0]) & LS_MASK & ~0xF
        if mnemonic.startswith("l"):
            cpu.r[dest] = cpu.memory.read(address, 16)
        else:
            cpu.memory.write(address, 16, cpu.r[dest])
        return nxt

    def controls(self, cpu, mnemonic, ops, nxt):
        dest = self.reg(ops[0])
        if mnemonic.endswith("d"):
            disp, base = self.disp(ops[1])
            address = (words(cpu.r[base])[0] + disp) & LS_MASK
        else:
            address = (words(cpu.r[self.reg(ops[1])])[0] + words(cpu.r[self.reg(ops[2])])[0]) & LS_MASK
        kind = mnemonic[1]
        width = {"b": 1, "h": 2, "w": 4, "d": 8}[kind]
        pos = address & 0xF
        pos -= pos % width
        mask = []
        for i in range(16):
            if pos <= i < pos + width:
                mask.append(0x03)
            else:
                mask.append(0x10 + i)
        cpu.r[dest] = pack_bytes(mask)
        return nxt

    def branch(self, cpu, mnemonic, ops, labels, index, nxt):
        def taken_word(reg):
            return words(cpu.r[self.reg(reg)])[0] == 0

        def taken_half(reg):
            return (words(cpu.r[self.reg(reg)])[0] & MASK16) == 0

        if mnemonic in ("br", "bra"):
            return self.target(labels, ops[0])
        if mnemonic in ("brsl", "brasl"):
            cpu.r[self.reg(ops[0])] = pack_words([(CODE + (index + 1) * 4) & MASK32, 0, 0, 0])
            return self.target(labels, ops[1])
        if mnemonic in ("brz", "brnz", "brhz", "brhnz"):
            zero = taken_half(ops[0]) if "h" in mnemonic[2:4] or mnemonic.startswith("brh") else taken_word(ops[0])
            want_zero = mnemonic.endswith("z") and not mnemonic.endswith("nz")
            if mnemonic in ("brz", "brhz"):
                want_zero = True
            else:
                want_zero = False
            if zero == want_zero:
                return self.target(labels, ops[1])
            return nxt
        if mnemonic == "iret":
            target = cpu.srr0
            # Examples continue by falling off when srr0 names the next label via before-state? 
            # Treat srr0 as a code address mapped like CODE.
            if CODE <= target < CODE + 4 * 4096:
                return (target - CODE) // 4
            raise ValueError("iret needs srr0 pointing into the example")
        link = mnemonic == "bisl"
        target_reg = ops[0] if mnemonic == "bi" else ops[1]
        dest = words(cpu.r[self.reg(target_reg)])[0] & ~3
        go = True
        if mnemonic in ("biz", "binz", "bihz", "bihnz"):
            zero = taken_half(ops[0]) if mnemonic.startswith("bih") else taken_word(ops[0])
            go = zero if mnemonic in ("biz", "bihz") else not zero
        if link:
            cpu.r[self.reg(ops[0])] = pack_words([(CODE + (index + 1) * 4) & MASK32, 0, 0, 0])
        if not go:
            return nxt
        if dest >= CODE:
            return (dest - CODE) // 4
        raise ValueError("indirect branch target is outside the example")

    def float_op(self, cpu, mnemonic, ops, nxt):
        dest = self.reg(ops[0])
        if mnemonic in ("fa", "fs", "fm", "fceq", "fcgt", "fcmeq", "fcmgt"):
            left, right = words_float(cpu.r[self.reg(ops[1])]), words_float(cpu.r[self.reg(ops[2])])
            out_bits = []
            for a, b in zip(left, right):
                if mnemonic == "fa":
                    out_bits.append(f32(a + b))
                elif mnemonic == "fs":
                    out_bits.append(f32(a - b))
                elif mnemonic == "fm":
                    out_bits.append(f32(a * b))
                elif mnemonic == "fceq":
                    out_bits.append(MASK32 if a == b else 0)
                elif mnemonic == "fcgt":
                    out_bits.append(MASK32 if a > b else 0)
                elif mnemonic == "fcmeq":
                    out_bits.append(MASK32 if abs(a) == abs(b) else 0)
                else:
                    out_bits.append(MASK32 if abs(a) > abs(b) else 0)
            cpu.r[dest] = pack_words(out_bits)
            return nxt
        if mnemonic in ("fma", "fms", "fnms"):
            left = words_float(cpu.r[self.reg(ops[1])])
            right = words_float(cpu.r[self.reg(ops[2])])
            addend = words_float(cpu.r[self.reg(ops[3])])
            out = []
            for a, b, c in zip(left, right, addend):
                prod = a * b
                if mnemonic == "fma":
                    out.append(f32(prod + c))
                elif mnemonic == "fms":
                    out.append(f32(prod - c))
                else:
                    out.append(f32(-(prod - c)))
            cpu.r[dest] = pack_words(out)
            return nxt
        if mnemonic in ("dfa", "dfs", "dfm", "dfceq", "dfcgt", "dfcmeq", "dfcmgt"):
            left, right = pair_float(cpu.r[self.reg(ops[1])]), pair_float(cpu.r[self.reg(ops[2])])
            out = []
            for a, b in zip(left, right):
                if mnemonic == "dfa":
                    out.append(a + b)
                elif mnemonic == "dfs":
                    out.append(a - b)
                elif mnemonic == "dfm":
                    out.append(a * b)
                elif mnemonic == "dfceq":
                    out.append(a == b)
                elif mnemonic == "dfcgt":
                    out.append(a > b)
                elif mnemonic == "dfcmeq":
                    out.append(abs(a) == abs(b))
                else:
                    out.append(abs(a) > abs(b))
            cpu.r[dest] = pack_pair(out, compare=mnemonic.startswith("dfc"))
            return nxt
        if mnemonic in ("dfma", "dfms", "dfnma", "dfnms"):
            left = pair_float(cpu.r[self.reg(ops[1])])
            right = pair_float(cpu.r[self.reg(ops[2])])
            acc = pair_float(cpu.r[dest])
            out = []
            for a, b, c in zip(left, right, acc):
                prod = a * b
                if mnemonic == "dfma":
                    out.append(prod + c)
                elif mnemonic == "dfms":
                    out.append(prod - c)
                elif mnemonic == "dfnma":
                    out.append(-(prod + c))
                else:
                    out.append(-(prod - c))
            cpu.r[dest] = pack_pair(out)
            return nxt
        if mnemonic == "fesd":
            src = words_float(cpu.r[self.reg(ops[1])])
            cpu.r[dest] = pack_pair([src[0], src[2]])
            return nxt
        if mnemonic == "frds":
            src = pair_float(cpu.r[self.reg(ops[1])])
            cpu.r[dest] = pack_words([f32(src[0]), 0, f32(src[1]), 0])
            return nxt
        if mnemonic in ("cflts", "cfltu", "csflt", "cuflt"):
            scale = self.imm(ops[2])
            src = cpu.r[self.reg(ops[1])]
            out = []
            for bits, value in zip(words(src), words_float(src)):
                if mnemonic == "cflts":
                    out.append(int(value * (2 ** scale)) & MASK32)
                elif mnemonic == "cfltu":
                    out.append(int(value * (2 ** scale)) & MASK32)
                elif mnemonic == "csflt":
                    out.append(f32(signed(bits, 32) / (2 ** scale)))
                else:
                    out.append(f32(bits / (2 ** scale)))
            cpu.r[dest] = pack_words(out)
            return nxt
        if mnemonic in ("frest", "frsqest"):
            src = words_float(cpu.r[self.reg(ops[1])])
            out = []
            for value in src:
                if value == 0:
                    out.append(0x7F800000)
                elif mnemonic == "frest":
                    out.append(f32(1.0 / value))
                else:
                    out.append(f32(1.0 / math.sqrt(abs(value))))
            cpu.r[dest] = pack_words(out)
            return nxt
        if mnemonic == "fi":
            ra = words(cpu.r[self.reg(ops[1])])
            rb = words_float(cpu.r[self.reg(ops[2])])
            # fi interpolates: RT = RA + RB * (1 - y) roughly; ISA uses a table.
            # Keep a simple linear form only for examples with small values? 
            raise ValueError("fi stays hand-worked")
        if mnemonic == "dftsv":
            src = pair_float(cpu.r[self.reg(ops[1])])
            flags = self.imm(ops[2])
            out = []
            for value in src:
                special = math.isnan(value) or math.isinf(value) or value == 0.0
                hit = False
                if flags & 0x40 and math.isnan(value):
                    hit = True
                if flags & 0x20 and math.isinf(value):
                    hit = True
                if flags & 0x10 and value == 0.0:
                    hit = True
                if flags & 0x08 and not special:
                    hit = True
                out.append(hit)
            cpu.r[dest] = pack_pair(out, compare=True)
            return nxt
        raise ValueError(mnemonic)

    @staticmethod
    def reg(text):
        text = text.strip().lower()
        if text.startswith("$"):
            text = text[1:]
        if text.startswith("r"):
            text = text[1:]
        if not text.isdigit() or not 0 <= int(text) <= 127:
            raise ValueError(f"unknown SPU register {text!r}")
        return int(text)

    @staticmethod
    def imm(text):
        text = text.strip()
        if text.endswith(":"):
            raise ValueError(text)
        return int(text, 0)

    @staticmethod
    def disp(text):
        match = re.fullmatch(r"(-?(?:0x)?[0-9a-fA-F]+)\((\$?r?\d+)\)", text.replace(" ", ""))
        if not match:
            raise ValueError(f"bad displacement {text!r}")
        return int(match.group(1), 0), SpuRunner.reg(match.group(2))

    @staticmethod
    def channel(text):
        text = text.strip().lower().replace("$", "")
        if text.startswith("ch"):
            return int(text[2:])
        raise ValueError(f"unknown channel {text!r}")

    @staticmethod
    def special(text):
        text = text.strip().lower().replace("$", "")
        if text.startswith("sp"):
            return int(text[2:])
        raise ValueError(f"unknown special register {text!r}")

    @staticmethod
    def target(labels, name):
        name = name.strip()
        if name in labels:
            return labels[name]
        try:
            address = int(name, 0)
        except ValueError as error:
            raise ValueError(f"unknown label {name!r}") from error
        if CODE <= address < CODE + 4 * 4096:
            return (address - CODE) // 4
        raise ValueError(f"branch target {name!r} is outside the example")


def halves_right_words(value):
    return [lane & MASK16 for lane in words(value)]


def words_float(value):
    return [struct.unpack(">f", lane.to_bytes(4, "big"))[0] for lane in words(value)]


def f32(value):
    return int.from_bytes(struct.pack(">f", float(value)), "big")


def pair_float(value):
    raw = value.to_bytes(16, "big")
    return [struct.unpack(">d", raw[0:8])[0], struct.unpack(">d", raw[8:16])[0]]


def pack_pair(values, compare=False):
    raw = b""
    for value in values:
        if compare:
            raw += (b"\xff" * 8) if value else (b"\x00" * 8)
        else:
            raw += struct.pack(">d", float(value))
    return int.from_bytes(raw, "big")


RUNNERS = {"spu": SpuRunner()}
