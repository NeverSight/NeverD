"""Opcode inventories and reference evaluators for the bytecode families.

The instruction reference documents JVM, DEX, CPython, Lua, LuaJIT, Luau,
classic Lua, WebAssembly and CIL the way it documents EVM and SBF: one entry
per mnemonic, and examples a small evaluator can run. The inventories below
are the names `check --complete` requires. The evaluators implement the
integer subset, IEEE floating-point bits, a small table or array heap, and
the WebAssembly SIMD and linear-memory operations the worked examples
use.
"""
from __future__ import annotations

import math
import re
import struct
from pathlib import Path

REPOSITORY = Path(__file__).resolve().parents[1]


def _read(relative):
    return (REPOSITORY / relative).read_text(encoding="utf-8")


def jvm_mnemonics():
    names = []
    for line in _read("lib/analysis/bytecode/jvm/Opcodes.def").splitlines():
        text = line.strip().rstrip(",")
        if text.startswith('"') and text.endswith('"'):
            names.append(text.strip('"'))
    return names


def dex_mnemonics():
    names = []

    def put(name):
        names.append(name)

    for _base, name in ((1, "move"), (4, "move-wide"), (7, "move-object")):
        put(name)
        put(name + "/from16")
        put(name + "/16")
    for name in ("move-result", "move-result-wide", "move-result-object",
                 "move-exception"):
        put(name)
    put("nop")
    put("return-void")
    for name in ("return", "return-wide", "return-object"):
        put(name)
    for name in ("const/4", "const/16", "const", "const/high16", "const-wide/16",
                 "const-wide/32", "const-wide", "const-wide/high16",
                 "const-string", "const-string/jumbo", "const-class",
                 "monitor-enter", "monitor-exit", "check-cast", "instance-of",
                 "array-length", "new-instance", "new-array", "filled-new-array",
                 "filled-new-array/range", "fill-array-data", "throw", "goto",
                 "goto/16", "goto/32", "packed-switch", "sparse-switch"):
        put(name)
    for name in ("cmpl-float", "cmpg-float", "cmpl-double", "cmpg-double",
                 "cmp-long"):
        put(name)
    for name in ("eq", "ne", "lt", "ge", "gt", "le"):
        put("if-" + name)
        put("if-" + name + "z")
    for name in ("aget", "aput", "iget", "iput", "sget", "sput"):
        for suffix in ("", "-wide", "-object", "-boolean", "-byte", "-char",
                       "-short"):
            put(name + suffix)
    for name in ("virtual", "super", "direct", "static", "interface"):
        put("invoke-" + name)
        put("invoke-" + name + "/range")
    for name in ("neg-int", "not-int", "neg-long", "not-long", "neg-float",
                 "neg-double", "int-to-long", "int-to-float", "int-to-double",
                 "long-to-int", "long-to-float", "long-to-double",
                 "float-to-int", "float-to-long", "float-to-double",
                 "double-to-int", "double-to-long", "double-to-float",
                 "int-to-byte", "int-to-char", "int-to-short"):
        put(name)
    for kind in ("int", "long", "float", "double"):
        integer = kind in ("int", "long")
        for operation in ("add", "sub", "mul", "div", "rem", "and", "or", "xor",
                          "shl", "shr", "ushr"):
            if not integer and operation == "and":
                break
            name = operation + "-" + kind
            put(name)
            put(name + "/2addr")
    code = 0
    for operation in ("add", "rsub", "mul", "div", "rem", "and", "or", "xor",
                      "shl", "shr", "ushr"):
        name = operation + "-int"
        if code < 8:
            put(name + ("" if code == 1 else "/lit16"))
        put(name + "/lit8")
        code += 1
    names.extend((
        "const-method-handle", "const-method-type",
        "invoke-polymorphic", "invoke-polymorphic/range",
        "invoke-custom", "invoke-custom/range",
    ))
    return names


def python_mnemonics():
    names = set()
    folder = REPOSITORY / "lib/analysis/bytecode/python"
    for path in folder.glob("*.def"):
        text = path.read_text(encoding="utf-8")
        names.update(re.findall(r"PYTHON_OPCODE\(\d+,\s*(\w+)", text))
        names.update(re.findall(r"PYTHON_DISK_OPCODE\(\d+,\s*(\w+)", text))
        names.update(re.findall(
            r'PYTHON_RELEASE_OPCODE\([^"]+"([^"]+)"', text))
    names.update(("LOAD_SMALL_INT", "LOAD_COMMON_CONSTANT", "PUSH_NULL", "CALL"))
    return sorted(names)


def _lua_table(source, name):
    match = re.search(
        rf"static constexpr llvm::StringRef {name}\[\] = \{{(.*?)\}};",
        source, re.S)
    return re.findall(r'"([A-Z0-9_]+)"', match.group(1))


def lua_mnemonics():
    source = _read("lib/analysis/bytecode/lua/Decode.cpp")
    names = []
    for table in ("P50", "P51", "P52", "P53", "P54", "P55"):
        for name in _lua_table(source, table):
            if name not in names:
                names.append(name)
    return names


def luajit_mnemonics():
    return _lua_table(_read("lib/analysis/bytecode/lua/Decode.cpp"), "J")


def luau_mnemonics():
    names = _lua_table(_read("lib/analysis/bytecode/lua/Decode.cpp"), "L")
    for extra in ("FORGLOOP_INEXT", "FORGLOOP_NEXT", "JUMPIFEQK",
                  "JUMPIFNOTEQK"):
        if extra not in names:
            names.append(extra)
    return names


def luastack_mnemonics():
    text = _read("lib/analysis/bytecode/lua/StackOpcodes.def")
    names = []
    for name in re.findall(r'\{"([A-Z0-9_]+)"', text):
        if name not in names:
            names.append(name)
    return names


def wasm_mnemonics():
    names = [
        "unreachable", "nop", "block", "loop", "if", "else", "throw",
        "throw_ref", "end", "br", "br_if", "br_table", "return", "call",
        "call_indirect", "return_call", "return_call_indirect", "call_ref",
        "return_call_ref", "try_table", "drop", "select",
        "local.get", "local.set", "local.tee", "global.get", "global.set",
        "table.get", "table.set", "table.size", "table.grow", "table.fill",
        "table.copy", "table.init", "elem.drop",
        "memory.size", "memory.grow", "memory.fill", "memory.copy",
        "memory.init", "data.drop",
        "ref.null", "ref.is_null", "ref.func", "ref.eq", "ref.as_non_null",
        "br_on_null", "br_on_non_null", "ref.i31", "i31.get_s", "i31.get_u",
        "any.convert_extern", "extern.convert_any", "ref.test", "ref.cast",
        "br_on_cast", "br_on_cast_fail",
        "struct.new", "struct.new_default", "struct.get", "struct.get_s",
        "struct.get_u", "struct.set",
        "array.new", "array.new_default", "array.new_fixed", "array.new_data",
        "array.new_elem", "array.get", "array.get_s", "array.get_u",
        "array.set", "array.len", "array.fill", "array.copy",
        "array.init_data", "array.init_elem",
        "i32.wrap_i64", "i64.extend_i32_s", "i64.extend_i32_u",
        "i32.extend8_s", "i32.extend16_s", "i64.extend8_s", "i64.extend16_s",
        "i64.extend32_s",
        "i32.trunc_sat_f32_s", "i32.trunc_sat_f32_u", "i32.trunc_sat_f64_s",
        "i32.trunc_sat_f64_u", "i64.trunc_sat_f32_s", "i64.trunc_sat_f32_u",
        "i64.trunc_sat_f64_s", "i64.trunc_sat_f64_u",
    ]
    for kind in ("i32", "i64"):
        names.append(f"{kind}.const")
        names.append(f"{kind}.eqz")
        for op in ("eq", "ne", "lt_s", "lt_u", "gt_s", "gt_u", "le_s", "le_u",
                   "ge_s", "ge_u"):
            names.append(f"{kind}.{op}")
        for op in ("clz", "ctz", "popcnt", "add", "sub", "mul", "div_s",
                   "div_u", "rem_s", "rem_u", "and", "or", "xor", "shl",
                   "shr_s", "shr_u", "rotl", "rotr"):
            names.append(f"{kind}.{op}")
        names.append(f"{kind}.load")
        names.append(f"{kind}.store")
    for kind, widths in (("i32", ("8_s", "8_u", "16_s", "16_u")),
                         ("i64", ("8_s", "8_u", "16_s", "16_u", "32_s",
                                  "32_u"))):
        for width in widths:
            names.append(f"{kind}.load{width}")
        store_widths = ("8", "16") if kind == "i32" else ("8", "16", "32")
        for width in store_widths:
            names.append(f"{kind}.store{width}")
    for kind in ("f32", "f64"):
        names.append(f"{kind}.const")
        for op in ("eq", "ne", "lt", "gt", "le", "ge"):
            names.append(f"{kind}.{op}")
        for op in ("abs", "neg", "ceil", "floor", "trunc", "nearest", "sqrt",
                   "add", "sub", "mul", "div", "min", "max", "copysign"):
            names.append(f"{kind}.{op}")
        names.append(f"{kind}.load")
        names.append(f"{kind}.store")
    for name in (
            "i32.trunc_f32_s", "i32.trunc_f32_u", "i32.trunc_f64_s",
            "i32.trunc_f64_u", "i64.trunc_f32_s", "i64.trunc_f32_u",
            "i64.trunc_f64_s", "i64.trunc_f64_u",
            "f32.convert_i32_s", "f32.convert_i32_u", "f32.convert_i64_s",
            "f32.convert_i64_u", "f32.demote_f64",
            "f64.convert_i32_s", "f64.convert_i32_u", "f64.convert_i64_s",
            "f64.convert_i64_u", "f64.promote_f32",
            "i32.reinterpret_f32", "i64.reinterpret_f64",
            "f32.reinterpret_i32", "f64.reinterpret_i64"):
        names.append(name)
    names.extend((
        "v128.load", "v128.load8x8_s", "v128.load8x8_u", "v128.load16x4_s",
        "v128.load16x4_u", "v128.load32x2_s", "v128.load32x2_u",
        "v128.load8_splat", "v128.load16_splat", "v128.load32_splat",
        "v128.load64_splat", "v128.store", "v128.const", "i8x16.shuffle",
        "i8x16.swizzle", "i8x16.splat", "i16x8.splat", "i32x4.splat",
        "i64x2.splat", "f32x4.splat", "f64x2.splat",
        "i8x16.extract_lane_s", "i8x16.extract_lane_u", "i8x16.replace_lane",
        "i16x8.extract_lane_s", "i16x8.extract_lane_u", "i16x8.replace_lane",
        "i32x4.extract_lane", "i32x4.replace_lane", "i64x2.extract_lane",
        "i64x2.replace_lane", "f32x4.extract_lane", "f32x4.replace_lane",
        "f64x2.extract_lane", "f64x2.replace_lane",
        "v128.not", "v128.and", "v128.andnot", "v128.or", "v128.xor",
        "v128.bitselect", "v128.any_true",
        "v128.load8_lane", "v128.load16_lane", "v128.load32_lane",
        "v128.load64_lane", "v128.store8_lane", "v128.store16_lane",
        "v128.store32_lane", "v128.store64_lane", "v128.load32_zero",
        "v128.load64_zero", "f32x4.demote_f64x2_zero",
        "f64x2.promote_low_f32x4",
    ))
    for shape in ("i8x16", "i16x8", "i32x4"):
        for op in ("eq", "ne", "lt_s", "lt_u", "gt_s", "gt_u", "le_s", "le_u",
                   "ge_s", "ge_u"):
            names.append(f"{shape}.{op}")
    for shape in ("f32x4", "f64x2"):
        for op in ("eq", "ne", "lt", "gt", "le", "ge"):
            names.append(f"{shape}.{op}")
    for shape in ("i8x16", "i16x8", "i32x4", "i64x2"):
        for op in ("abs", "neg", "all_true", "bitmask", "shl", "shr_s", "shr_u",
                   "add", "sub"):
            names.append(f"{shape}.{op}")
    names.extend((
        "i8x16.popcnt", "i16x8.q15mulr_sat_s",
        "i8x16.narrow_i16x8_s", "i8x16.narrow_i16x8_u",
        "i16x8.narrow_i32x4_s", "i16x8.narrow_i32x4_u",
        "i16x8.extend_low_i8x16_s", "i16x8.extend_high_i8x16_s",
        "i16x8.extend_low_i8x16_u", "i16x8.extend_high_i8x16_u",
        "i32x4.extend_low_i16x8_s", "i32x4.extend_high_i16x8_s",
        "i32x4.extend_low_i16x8_u", "i32x4.extend_high_i16x8_u",
        "i64x2.extend_low_i32x4_s", "i64x2.extend_high_i32x4_s",
        "i64x2.extend_low_i32x4_u", "i64x2.extend_high_i32x4_u",
        "i8x16.add_sat_s", "i8x16.add_sat_u", "i8x16.sub_sat_s",
        "i8x16.sub_sat_u", "i16x8.add_sat_s", "i16x8.add_sat_u",
        "i16x8.sub_sat_s", "i16x8.sub_sat_u",
        "i16x8.mul", "i32x4.mul", "i64x2.mul",
        "i8x16.min_s", "i8x16.min_u", "i8x16.max_s", "i8x16.max_u",
        "i16x8.min_s", "i16x8.min_u", "i16x8.max_s", "i16x8.max_u",
        "i32x4.min_s", "i32x4.min_u", "i32x4.max_s", "i32x4.max_u",
        "i8x16.avgr_u", "i16x8.avgr_u", "i32x4.dot_i16x8_s",
        "i16x8.extadd_pairwise_i8x16_s", "i16x8.extadd_pairwise_i8x16_u",
        "i32x4.extadd_pairwise_i16x8_s", "i32x4.extadd_pairwise_i16x8_u",
        "i16x8.extmul_low_i8x16_s", "i16x8.extmul_high_i8x16_s",
        "i16x8.extmul_low_i8x16_u", "i16x8.extmul_high_i8x16_u",
        "i32x4.extmul_low_i16x8_s", "i32x4.extmul_high_i16x8_s",
        "i32x4.extmul_low_i16x8_u", "i32x4.extmul_high_i16x8_u",
        "i64x2.extmul_low_i32x4_s", "i64x2.extmul_high_i32x4_s",
        "i64x2.extmul_low_i32x4_u", "i64x2.extmul_high_i32x4_u",
        "i64x2.eq", "i64x2.ne", "i64x2.lt_s", "i64x2.gt_s", "i64x2.le_s",
        "i64x2.ge_s",
        "f32x4.ceil", "f32x4.floor", "f32x4.trunc", "f32x4.nearest",
        "f64x2.ceil", "f64x2.floor", "f64x2.trunc", "f64x2.nearest",
        "f32x4.abs", "f32x4.neg", "f32x4.sqrt", "f32x4.add", "f32x4.sub",
        "f32x4.mul", "f32x4.div", "f32x4.min", "f32x4.max", "f32x4.pmin",
        "f32x4.pmax", "f64x2.abs", "f64x2.neg", "f64x2.sqrt", "f64x2.add",
        "f64x2.sub", "f64x2.mul", "f64x2.div", "f64x2.min", "f64x2.max",
        "f64x2.pmin", "f64x2.pmax",
        "i32x4.trunc_sat_f32x4_s", "i32x4.trunc_sat_f32x4_u",
        "f32x4.convert_i32x4_s", "f32x4.convert_i32x4_u",
        "i32x4.trunc_sat_f64x2_s_zero", "i32x4.trunc_sat_f64x2_u_zero",
        "f64x2.convert_low_i32x4_s", "f64x2.convert_low_i32x4_u",
        "i8x16.relaxed_swizzle", "i32x4.relaxed_trunc_f32x4_s",
        "i32x4.relaxed_trunc_f32x4_u", "i32x4.relaxed_trunc_f64x2_s_zero",
        "i32x4.relaxed_trunc_f64x2_u_zero", "f32x4.relaxed_madd",
        "f32x4.relaxed_nmadd", "f64x2.relaxed_madd", "f64x2.relaxed_nmadd",
        "i8x16.relaxed_laneselect", "i16x8.relaxed_laneselect",
        "i32x4.relaxed_laneselect", "i64x2.relaxed_laneselect",
        "f32x4.relaxed_min", "f32x4.relaxed_max", "f64x2.relaxed_min",
        "f64x2.relaxed_max", "i16x8.relaxed_q15mulr_s",
        "i16x8.relaxed_dot_i8x16_i7x16_s",
        "i32x4.relaxed_dot_i8x16_i7x16_add_s",
    ))
    unique = []
    for name in names:
        if name not in unique:
            unique.append(name)
    return unique


def cil_mnemonics():
    return [
        "nop", "break", "ldarg.0", "ldarg.1", "ldarg.2", "ldarg.3", "ldloc.0",
        "ldloc.1", "ldloc.2", "ldloc.3", "stloc.0", "stloc.1", "stloc.2",
        "stloc.3", "ldarg.s", "ldarga.s", "starg.s", "ldloc.s", "ldloca.s",
        "stloc.s", "ldnull", "ldc.i4.m1", "ldc.i4.0", "ldc.i4.1", "ldc.i4.2",
        "ldc.i4.3", "ldc.i4.4", "ldc.i4.5", "ldc.i4.6", "ldc.i4.7", "ldc.i4.8",
        "ldc.i4.s", "ldc.i4", "ldc.i8", "ldc.r4", "ldc.r8", "dup", "pop",
        "jmp", "call", "calli", "ret", "br.s", "brfalse.s", "brtrue.s",
        "beq.s", "bge.s", "bgt.s", "ble.s", "blt.s", "bne.un.s", "bge.un.s",
        "bgt.un.s", "ble.un.s", "blt.un.s", "br", "brfalse", "brtrue", "beq",
        "bge", "bgt", "ble", "blt", "bne.un", "bge.un", "bgt.un", "ble.un",
        "blt.un", "switch", "ldind.i1", "ldind.u1", "ldind.i2", "ldind.u2",
        "ldind.i4", "ldind.u4", "ldind.i8", "ldind.i", "ldind.r4", "ldind.r8",
        "ldind.ref", "stind.ref", "stind.i1", "stind.i2", "stind.i4",
        "stind.i8", "stind.r4", "stind.r8", "add", "sub", "mul", "div",
        "div.un", "rem", "rem.un", "and", "or", "xor", "shl", "shr", "shr.un",
        "neg", "not", "conv.i1", "conv.i2", "conv.i4", "conv.i8", "conv.r4",
        "conv.r8", "conv.u4", "conv.u8", "callvirt", "cpobj", "ldobj", "ldstr",
        "newobj", "castclass", "isinst", "conv.r.un", "unbox", "throw",
        "ldfld", "ldflda", "stfld", "ldsfld", "ldsflda", "stsfld", "stobj",
        "conv.ovf.i1.un", "conv.ovf.i2.un", "conv.ovf.i4.un",
        "conv.ovf.i8.un", "conv.ovf.u1.un", "conv.ovf.u2.un",
        "conv.ovf.u4.un", "conv.ovf.u8.un", "conv.ovf.i.un", "conv.ovf.u.un",
        "box", "newarr", "ldlen", "ldelema", "ldelem.i1", "ldelem.u1",
        "ldelem.i2", "ldelem.u2", "ldelem.i4", "ldelem.u4", "ldelem.i8",
        "ldelem.i", "ldelem.r4", "ldelem.r8", "ldelem.ref", "stelem.i",
        "stelem.i1", "stelem.i2", "stelem.i4", "stelem.i8", "stelem.r4",
        "stelem.r8", "stelem.ref", "ldelem", "stelem", "unbox.any",
        "conv.ovf.i1", "conv.ovf.u1", "conv.ovf.i2", "conv.ovf.u2",
        "conv.ovf.i4", "conv.ovf.u4", "conv.ovf.i8", "conv.ovf.u8",
        "refanyval", "ckfinite", "mkrefany", "ldtoken", "conv.u2", "conv.u1",
        "conv.i", "conv.ovf.i", "conv.ovf.u", "add.ovf", "add.ovf.un",
        "mul.ovf", "mul.ovf.un", "sub.ovf", "sub.ovf.un", "endfinally",
        "leave", "leave.s", "stind.i", "conv.u", "arglist", "ceq", "cgt",
        "cgt.un", "clt", "clt.un", "ldftn", "ldvirtftn", "ldarg", "ldarga",
        "starg", "ldloc", "ldloca", "stloc", "localloc", "endfilter",
        "unaligned.", "volatile.", "tail.", "initobj", "constrained.", "cpblk",
        "initblk", "rethrow", "sizeof", "refanytype", "readonly.",
    ]


INVENTORIES = {
    "jvm": jvm_mnemonics,
    "dex": dex_mnemonics,
    "python": python_mnemonics,
    "lua": lua_mnemonics,
    "luajit": luajit_mnemonics,
    "luau": luau_mnemonics,
    "luastack": luastack_mnemonics,
    "wasm": wasm_mnemonics,
    "cil": cil_mnemonics,
}


def entry_key(family, mnemonic):
    return mnemonic.lower()



def _i32(value):
    value &= 0xFFFFFFFF
    return value - 0x100000000 if value & 0x80000000 else value


def _u32(value):
    return value & 0xFFFFFFFF


def _i64(value):
    value &= 0xFFFFFFFFFFFFFFFF
    return value - 0x10000000000000000 if value & 0x8000000000000000 else value


def _u64(value):
    return value & 0xFFFFFFFFFFFFFFFF


def _split(asm):
    return [part.strip() for part in re.split(r"[;\n]", asm) if part.strip()]


def _program(asm):
    """Split an example into instructions and a label map."""
    instructions, labels = [], {}
    for part in _split(asm):
        if part.endswith(":") and " " not in part[:-1] and part[:-1]:
            labels[part[:-1].lower()] = len(instructions)
            continue
        op, _, operand = part.partition(" ")
        instructions.append((op.lower(), operand.strip()))
    return instructions, labels


def _target(operand, labels, pc):
    text = operand.split(",")[-1].strip()
    if text.lower() in labels:
        return labels[text.lower()]
    if text[:1] in "+-" or text.isdigit() or (text[:2].lower() == "0x"):
        return pc + 1 + int(text, 0)
    raise ValueError(f"unknown branch target {operand!r}")


def _args(operand):
    return [part.strip() for part in operand.split(",") if part.strip()]


def _state_map(pairs):
    return {name: int(value, 0) for name, value in pairs}


def _f32_from_bits(bits):
    return struct.unpack("<f", struct.pack("<I", bits & 0xFFFFFFFF))[0]


def _f32_to_bits(value):
    try:
        return struct.unpack("<I", struct.pack("<f", float(value)))[0]
    except OverflowError:
        return 0xFF800000 if value < 0 else 0x7F800000


def _f64_from_bits(bits):
    return struct.unpack("<d", struct.pack("<Q", bits & 0xFFFFFFFFFFFFFFFF))[0]


def _f64_to_bits(value):
    return struct.unpack("<Q", struct.pack("<d", float(value)))[0]


def _parse_float(text):
    return float(text)


def _fp_cmp(left, right, nan_result):
    if math.isnan(left) or math.isnan(right):
        return nan_result
    if left < right:
        return -1
    if left > right:
        return 1
    return 0


def _trunc_div(left, right):
    quotient = abs(left) // abs(right)
    return -quotient if (left < 0) != (right < 0) else quotient


def _fp_arith(kind, left, right):
    """IEEE arithmetic, with the infinities and NaN a zero divisor gives."""
    if kind == "add":
        return left + right
    if kind == "sub":
        return left - right
    if kind == "mul":
        return left * right
    if kind == "div":
        if right == 0:
            if left == 0 or math.isnan(left):
                return math.nan
            return math.copysign(math.inf, left) * math.copysign(1.0, right)
        return left / right
    if right == 0 or math.isinf(left) or math.isnan(left) or math.isnan(right):
        return math.nan
    return math.fmod(left, right)


def _fp_to_int(value, width, signed=True):
    """Saturating conversion toward zero; NaN gives 0."""
    if math.isnan(value):
        return 0
    low, high = ((-(1 << (width - 1)), (1 << (width - 1)) - 1) if signed
                 else (0, (1 << width) - 1))
    return int(max(low, min(high, value))) & ((1 << width) - 1)


def _exact(op, value):
    """A float result of an integer-valued evaluator must be a whole number."""
    if value != int(value):
        raise ValueError(f"{op} of a non-integral result")
    return int(value)


class _Falsy(int):
    """Lua nil or false, and Python None: reported as 0, unlike the number 0."""


_FALSY = _Falsy(0)


def _truthy(value):
    return not isinstance(value, _Falsy)


def _narrow(value, width, signed):
    value &= (1 << width) - 1
    return _signed_lane(value, width) if signed else value


def _rk(arg, regs, constants):
    if arg in constants:
        return constants[arg]
    if arg in regs:
        return regs[arg]
    return int(arg, 0)


def _table_len(table):
    length = 0
    while (length + 1) in table:
        length += 1
    return length


def _lanes(value, width):
    mask = (1 << width) - 1
    return [(value >> (index * width)) & mask for index in range(128 // width)]


def _pack(lanes, width):
    packed = 0
    mask = (1 << width) - 1
    for index, lane in enumerate(lanes):
        packed |= (lane & mask) << (index * width)
    return packed


def _signed_lane(value, width):
    sign = 1 << (width - 1)
    return value - (1 << width) if value & sign else value


def _sat_s(value, width):
    low, high = -(1 << (width - 1)), (1 << (width - 1)) - 1
    return max(low, min(high, value)) & ((1 << width) - 1)


def _sat_u(value, width):
    return max(0, min((1 << width) - 1, value))


def _simd_width(kind):
    return {"i8x16": 8, "i16x8": 16, "i32x4": 32, "i64x2": 64}[kind]


class BytecodeRunner:
    pad = {}
    memory_width = 8

    def run(self, example):
        state = self.execute(example)
        result = []
        for spec in example["report"]:
            name = spec.split(":")[0]
            if name not in state:
                raise ValueError(f"{name} is not in the recorded state")
            result.append([name, f"0x{state[name] & ((1 << 64) - 1):x}"])
        return result


class JvmRunner(BytecodeRunner):
    family = "jvm"

    def execute(self, example):
        stack, locals_, heap = [], [0] * 16, []
        for name, value in example.get("before", []):
            if name.startswith("stack["):
                index = int(name[6:-1])
                while len(stack) <= index:
                    stack.append(0)
                stack[index] = int(value, 0)
            elif name.startswith("local["):
                locals_[int(name[6:-1])] = int(value, 0)
            else:
                raise ValueError(f"unknown JVM state {name!r}")
        # before lists stack[0] as the top, matching EVM.
        stack = list(reversed(stack)) if stack else []

        def push(value):
            stack.append(value)

        def pop():
            if not stack:
                raise ValueError("JVM stack underflow")
            return stack.pop()

        program, labels = _program(example["asm"])
        pc, steps = 0, 0
        while pc < len(program):
            steps += 1
            if steps > 4096:
                raise ValueError("JVM step limit exceeded")
            op, operand = program[pc]
            next_pc = pc + 1
            if op == "nop":
                pass
            elif op.startswith("iconst_"):
                push(_u32(-1 if op.endswith("m1") else int(op.split("_")[1])))
            elif op in ("bipush", "sipush", "ldc", "ldc_w"):
                push(_u32(int(operand, 0)))
            elif op in ("lconst_0", "lconst_1"):
                push(int(op[-1]))
            elif op == "ldc2_w":
                push(_u64(int(operand, 0)))
            elif op == "iload":
                push(locals_[int(operand, 0)])
            elif re.fullmatch(r"iload_[0-3]", op):
                push(locals_[int(op[-1])])
            elif op == "lload":
                push(locals_[int(operand, 0)])
            elif re.fullmatch(r"lload_[0-3]", op):
                push(locals_[int(op[-1])])
            elif op == "istore":
                locals_[int(operand, 0)] = pop()
            elif re.fullmatch(r"istore_[0-3]", op):
                locals_[int(op[-1])] = pop()
            elif op == "lstore":
                locals_[int(operand, 0)] = pop()
            elif re.fullmatch(r"lstore_[0-3]", op):
                locals_[int(op[-1])] = pop()
            elif op == "iadd":
                push(_u32(pop() + pop()))
            elif op == "isub":
                b, a = pop(), pop()
                push(_u32(a - b))
            elif op == "imul":
                push(_u32(pop() * pop()))
            elif op == "idiv":
                b, a = pop(), pop()
                if _i32(b) == 0:
                    raise ValueError("idiv by zero")
                push(_u32(int(_i32(a) / _i32(b))))
            elif op == "irem":
                b, a = pop(), pop()
                if _i32(b) == 0:
                    raise ValueError("irem by zero")
                sa, sb = _i32(a), _i32(b)
                push(_u32(sa - int(sa / sb) * sb))
            elif op == "ineg":
                push(_u32(-_i32(pop())))
            elif op == "iand":
                push(_u32(pop() & pop()))
            elif op == "ior":
                push(_u32(pop() | pop()))
            elif op == "ixor":
                push(_u32(pop() ^ pop()))
            elif op == "ishl":
                b, a = pop(), pop()
                push(_u32(a << (b & 31)))
            elif op == "ishr":
                b, a = pop(), pop()
                push(_u32(_i32(a) >> (b & 31)))
            elif op == "iushr":
                b, a = pop(), pop()
                push(_u32(a) >> (b & 31))
            elif op == "ladd":
                push(_u64(pop() + pop()))
            elif op == "lsub":
                b, a = pop(), pop()
                push(_u64(a - b))
            elif op == "lmul":
                push(_u64(pop() * pop()))
            elif op == "ldiv":
                b, a = pop(), pop()
                if _i64(b) == 0:
                    raise ValueError("ldiv by zero")
                push(_u64(_trunc_div(_i64(a), _i64(b))))
            elif op == "lrem":
                b, a = pop(), pop()
                if _i64(b) == 0:
                    raise ValueError("lrem by zero")
                sa, sb = _i64(a), _i64(b)
                push(_u64(sa - _trunc_div(sa, sb) * sb))
            elif op == "lneg":
                push(_u64(-_i64(pop())))
            elif op == "land":
                push(_u64(pop()) & _u64(pop()))
            elif op == "lor":
                push(_u64(pop()) | _u64(pop()))
            elif op == "lxor":
                push(_u64(pop()) ^ _u64(pop()))
            elif op == "lshl":
                b, a = pop(), pop()
                push(_u64(a << (b & 63)))
            elif op == "lshr":
                b, a = pop(), pop()
                push(_u64(_i64(a) >> (b & 63)))
            elif op == "lushr":
                b, a = pop(), pop()
                push(_u64(a) >> (b & 63))
            elif op == "lcmp":
                b, a = _i64(pop()), _i64(pop())
                push(_u32(0 if a == b else (1 if a > b else -1)))
            elif op == "i2b":
                value = pop() & 0xFF
                push(_u32(value - 0x100 if value & 0x80 else value))
            elif op == "i2c":
                push(pop() & 0xFFFF)
            elif op == "i2s":
                value = pop() & 0xFFFF
                push(_u32(value - 0x10000 if value & 0x8000 else value))
            elif op == "i2l":
                push(_u64(_i32(pop())))
            elif op == "l2i":
                push(_u32(pop()))
            elif op == "pop":
                pop()
            elif op == "pop2":
                pop()
                pop()
            elif op == "dup":
                stack.append(stack[-1])
            elif op == "dup_x1":
                value = pop()
                under = pop()
                push(value)
                push(under)
                push(value)
            elif op == "dup_x2":
                value = pop()
                second = pop()
                third = pop()
                push(value)
                push(third)
                push(second)
                push(value)
            elif op == "dup2":
                second, first = stack[-1], stack[-2]
                push(first)
                push(second)
            elif op == "dup2_x1":
                second, first, under = pop(), pop(), pop()
                push(first)
                push(second)
                push(under)
                push(first)
                push(second)
            elif op == "dup2_x2":
                second, first = pop(), pop()
                under2, under1 = pop(), pop()
                push(first)
                push(second)
                push(under1)
                push(under2)
                push(first)
                push(second)
            elif op == "swap":
                stack[-1], stack[-2] = stack[-2], stack[-1]
            elif op == "iinc":
                index, delta = operand.replace(",", " ").split()
                locals_[int(index, 0)] = _u32(locals_[int(index, 0)] + int(delta, 0))
            elif op in ("goto", "goto_w"):
                next_pc = _target(operand, labels, pc)
            elif op in ("ifeq", "ifne", "iflt", "ifge", "ifgt", "ifle"):
                value = _i32(pop())
                taken = {"ifeq": value == 0, "ifne": value != 0, "iflt": value < 0,
                         "ifge": value >= 0, "ifgt": value > 0, "ifle": value <= 0}[op]
                if taken:
                    next_pc = _target(operand, labels, pc)
            elif op.startswith("if_icmp"):
                right, left = _i32(pop()), _i32(pop())
                kind = op[len("if_icmp"):]
                taken = {"eq": left == right, "ne": left != right, "lt": left < right,
                         "ge": left >= right, "gt": left > right, "le": left <= right}[kind]
                if taken:
                    next_pc = _target(operand, labels, pc)
            elif op in ("ireturn", "lreturn", "return", "areturn"):
                break
            elif op == "wide":
                raise ValueError("wide is a prefix; write the widened instruction")
            elif op == "aconst_null":
                push(0)
            elif op == "aload":
                push(locals_[int(operand, 0)])
            elif re.fullmatch(r"aload_[0-3]", op):
                push(locals_[int(op[-1])])
            elif op == "astore":
                locals_[int(operand, 0)] = pop()
            elif re.fullmatch(r"astore_[0-3]", op):
                locals_[int(op[-1])] = pop()
            elif op in ("newarray", "anewarray"):
                count = _i32(pop())
                if count < 0:
                    raise ValueError("newarray of a negative length")
                heap.append([0] * count)
                push(len(heap))
            elif op == "arraylength":
                ref = pop()
                if ref <= 0 or ref > len(heap):
                    raise ValueError("arraylength of a missing array")
                push(len(heap[ref - 1]))
            elif op in ("iaload", "baload", "caload", "saload", "aaload", "laload"):
                index, ref = _i32(pop()), pop()
                if ref <= 0 or ref > len(heap):
                    raise ValueError(f"{op} of a missing array")
                push(heap[ref - 1][index])
            elif op in ("iastore", "bastore", "castore", "sastore", "aastore", "lastore"):
                value, index, ref = pop(), _i32(pop()), pop()
                if ref <= 0 or ref > len(heap):
                    raise ValueError(f"{op} of a missing array")
                if op == "bastore":
                    value = _u32(_narrow(value, 8, True))
                elif op == "castore":
                    value = _narrow(value, 16, False)
                elif op == "sastore":
                    value = _u32(_narrow(value, 16, True))
                heap[ref - 1][index] = value
            elif op in ("ifnull", "ifnonnull"):
                value = pop()
                if (value == 0) == (op == "ifnull"):
                    next_pc = _target(operand, labels, pc)
            elif op in ("if_acmpeq", "if_acmpne"):
                right, left = pop(), pop()
                if (left == right) == (op == "if_acmpeq"):
                    next_pc = _target(operand, labels, pc)
            elif op == "tableswitch":
                default, low, *cases = operand.split()
                index = _i32(pop()) - int(low, 0)
                chosen = cases[index] if 0 <= index < len(cases) else default
                next_pc = _target(chosen, labels, pc)
            elif op == "lookupswitch":
                default, *pairs = operand.split()
                cases = {int(match, 0): label for match, label in zip(pairs[0::2], pairs[1::2])}
                next_pc = _target(cases.get(_i32(pop()), default), labels, pc)
            elif op in ("fconst_0", "fconst_1", "fconst_2"):
                push(_f32_to_bits(float(op[-1])))
            elif op in ("dconst_0", "dconst_1"):
                push(_f64_to_bits(float(op[-1])))
            elif op in ("fload", "dload"):
                push(locals_[int(operand, 0)])
            elif re.fullmatch(r"[fd]load_[0-3]", op):
                push(locals_[int(op[-1])])
            elif op in ("fstore", "dstore"):
                locals_[int(operand, 0)] = pop()
            elif re.fullmatch(r"[fd]store_[0-3]", op):
                locals_[int(op[-1])] = pop()
            elif op in ("fadd", "fsub", "fmul", "fdiv", "frem",
                        "dadd", "dsub", "dmul", "ddiv", "drem"):
                decode, encode = ((_f32_from_bits, _f32_to_bits) if op[0] == "f"
                                  else (_f64_from_bits, _f64_to_bits))
                right, left = decode(pop()), decode(pop())
                push(encode(_fp_arith(op[1:], left, right)))
            elif op == "fneg":
                push(_f32_to_bits(-_f32_from_bits(pop())))
            elif op == "dneg":
                push(_f64_to_bits(-_f64_from_bits(pop())))
            elif op in ("fcmpl", "fcmpg"):
                right, left = _f32_from_bits(pop()), _f32_from_bits(pop())
                push(_u32(_fp_cmp(left, right, -1 if op == "fcmpl" else 1)))
            elif op in ("dcmpl", "dcmpg"):
                right, left = _f64_from_bits(pop()), _f64_from_bits(pop())
                push(_u32(_fp_cmp(left, right, -1 if op == "dcmpl" else 1)))
            elif op == "i2f":
                push(_f32_to_bits(float(_i32(pop()))))
            elif op == "i2d":
                push(_f64_to_bits(float(_i32(pop()))))
            elif op == "l2f":
                push(_f32_to_bits(float(_i64(pop()))))
            elif op == "l2d":
                push(_f64_to_bits(float(_i64(pop()))))
            elif op == "f2i":
                value = _f32_from_bits(pop())
                push(_fp_to_int(value, 32))
            elif op == "d2i":
                value = _f64_from_bits(pop())
                push(_fp_to_int(value, 32))
            elif op == "f2l":
                value = _f32_from_bits(pop())
                push(_fp_to_int(value, 64))
            elif op == "d2l":
                value = _f64_from_bits(pop())
                push(_fp_to_int(value, 64))
            elif op == "f2d":
                push(_f64_to_bits(_f32_from_bits(pop())))
            elif op == "d2f":
                push(_f32_to_bits(_f64_from_bits(pop())))
            elif op in ("faload", "daload"):
                index, ref = _i32(pop()), pop()
                if ref <= 0 or ref > len(heap):
                    raise ValueError(f"{op} of a missing array")
                push(heap[ref - 1][index])
            elif op in ("fastore", "dastore"):
                value, index, ref = pop(), _i32(pop()), pop()
                if ref <= 0 or ref > len(heap):
                    raise ValueError(f"{op} of a missing array")
                heap[ref - 1][index] = value
            elif op in ("freturn", "dreturn"):
                break
            else:
                raise ValueError(f"the JVM evaluator does not implement {op!r}")
            pc = next_pc
        top_first = list(reversed(stack))
        state = {f"stack[{i}]": value for i, value in enumerate(top_first)}
        state.update({f"local[{i}]": value for i, value in enumerate(locals_)})
        return state


class DexRunner(BytecodeRunner):
    family = "dex"

    def execute(self, example):
        regs = {f"v{i}": 0 for i in range(16)}
        heap = []
        for name, value in example.get("before", []):
            if name not in regs:
                raise ValueError(f"unknown DEX state {name!r}")
            regs[name] = int(value, 0)

        program, labels = _program(example["asm"])
        pc, steps = 0, 0
        while pc < len(program):
            steps += 1
            if steps > 4096:
                raise ValueError("DEX step limit exceeded")
            op, operand = program[pc]
            args = _args(operand)
            next_pc = pc + 1
            if ("-to-" in op or op.startswith("neg-")) and len(args) != 2:
                raise ValueError(f"{op} takes two registers")
            if op == "nop":
                pass
            elif op in ("const/4", "const/16", "const"):
                regs[args[0]] = _u32(int(args[1], 0))
            elif op == "const/high16":
                regs[args[0]] = _u32(int(args[1], 0) << 16)
            elif op in ("const-wide/16", "const-wide/32", "const-wide"):
                regs[args[0]] = _u64(int(args[1], 0))
            elif op == "const-wide/high16":
                regs[args[0]] = _u64(int(args[1], 0) << 48)
            elif op in ("move", "move/from16", "move/16",
                        "move-wide", "move-wide/from16", "move-wide/16",
                        "move-object", "move-object/from16", "move-object/16"):
                regs[args[0]] = regs[args[1]]
            elif op == "neg-int":
                regs[args[0]] = _u32(-_i32(regs[args[1]]))
            elif op == "not-int":
                regs[args[0]] = _u32(~regs[args[1]])
            elif op == "neg-long":
                regs[args[0]] = _u64(-_i64(regs[args[1]]))
            elif op == "not-long":
                regs[args[0]] = _u64(~regs[args[1]])
            elif op == "int-to-long":
                regs[args[0]] = _u64(_i32(regs[args[1]]))
            elif op == "long-to-int":
                regs[args[0]] = _u32(regs[args[1]])
            elif op == "int-to-byte":
                value = regs[args[1]] & 0xFF
                regs[args[0]] = _u32(value - 0x100 if value & 0x80 else value)
            elif op == "int-to-char":
                regs[args[0]] = regs[args[1]] & 0xFFFF
            elif op == "int-to-short":
                value = regs[args[1]] & 0xFFFF
                regs[args[0]] = _u32(value - 0x10000 if value & 0x8000 else value)
            elif op == "cmp-long":
                left, right = _i64(regs[args[1]]), _i64(regs[args[2]])
                regs[args[0]] = 0 if left == right else (1 if left > right else -1)
                regs[args[0]] = _u32(regs[args[0]])
            elif "/lit" in op:
                regs[args[0]] = self._binop(op, regs[args[1]], int(args[2], 0))
            elif (op.endswith("/2addr") and "-float" not in op and "-double" not in op) or (
                    op.endswith(("-int", "-long")) and "-to-" not in op and len(args) == 2):
                dest, src = args[0], args[1]
                regs[dest] = self._binop(op, regs[dest], regs[src])
            elif op == "rsub-int":
                if len(args) != 3:
                    raise ValueError("rsub-int needs a destination, a register and a literal")
                regs[args[0]] = _u32(int(args[2], 0) - _i32(regs[args[1]]))
            elif op.endswith(("-int", "-long")) and "-to-" not in op and len(args) == 3:
                regs[args[0]] = self._binop(op, regs[args[1]], regs[args[2]])
            elif op in ("goto", "goto/16", "goto/32"):
                next_pc = _target(operand, labels, pc)
            elif op.startswith("if-") and not op.endswith("z"):
                kind = op[3:]
                left, right = _i32(regs[args[0]]), _i32(regs[args[1]])
                taken = {"eq": left == right, "ne": left != right, "lt": left < right,
                         "ge": left >= right, "gt": left > right, "le": left <= right}[kind]
                if taken:
                    next_pc = _target(args[2], labels, pc)
            elif op.startswith("if-") and op.endswith("z"):
                kind = op[3:-1]
                value = _i32(regs[args[0]])
                taken = {"eq": value == 0, "ne": value != 0, "lt": value < 0,
                         "ge": value >= 0, "gt": value > 0, "le": value <= 0}[kind]
                if taken:
                    next_pc = _target(args[1], labels, pc)
            elif op in ("return", "return-wide", "return-void", "return-object"):
                break
            elif op == "new-array":
                count = _i32(regs[args[1]])
                if count < 0:
                    raise ValueError("new-array of a negative length")
                heap.append([0] * count)
                regs[args[0]] = len(heap)
            elif op == "array-length":
                ref = regs[args[1]]
                if ref <= 0 or ref > len(heap):
                    raise ValueError("array-length of a missing array")
                regs[args[0]] = len(heap[ref - 1])
            elif op.startswith("aget"):
                ref, index = regs[args[1]], _i32(regs[args[2]])
                if ref <= 0 or ref > len(heap):
                    raise ValueError(f"{op} of a missing array")
                regs[args[0]] = heap[ref - 1][index]
            elif op.startswith("aput"):
                ref, index = regs[args[1]], _i32(regs[args[2]])
                if ref <= 0 or ref > len(heap):
                    raise ValueError(f"{op} of a missing array")
                value = regs[args[0]]
                if op == "aput-byte":
                    value = _u32(_narrow(value, 8, True))
                elif op == "aput-char":
                    value = _narrow(value, 16, False)
                elif op == "aput-short":
                    value = _u32(_narrow(value, 16, True))
                heap[ref - 1][index] = value
            elif op == "packed-switch":
                parts = args[1:]
                first = int(parts[0], 0)
                targets = parts[1:]
                key = _i32(regs[args[0]])
                if first <= key < first + len(targets):
                    next_pc = _target(targets[key - first], labels, pc)
            elif op == "sparse-switch":
                parts = args[1:]
                key = _i32(regs[args[0]])
                for match, label in zip(parts[0::2], parts[1::2]):
                    if key == int(match, 0):
                        next_pc = _target(label, labels, pc)
                        break
            elif op in ("add-float", "sub-float", "mul-float", "div-float", "rem-float",
                        "add-float/2addr", "sub-float/2addr", "mul-float/2addr",
                        "div-float/2addr", "rem-float/2addr"):
                self._float_binop(op, regs, args, 32)
            elif op in ("add-double", "sub-double", "mul-double", "div-double", "rem-double",
                        "add-double/2addr", "sub-double/2addr", "mul-double/2addr",
                        "div-double/2addr", "rem-double/2addr"):
                self._float_binop(op, regs, args, 64)
            elif op == "neg-float":
                regs[args[0]] = _f32_to_bits(-_f32_from_bits(regs[args[1]]))
            elif op == "neg-double":
                regs[args[0]] = _f64_to_bits(-_f64_from_bits(regs[args[1]]))
            elif op in ("cmpl-float", "cmpg-float"):
                left, right = _f32_from_bits(regs[args[1]]), _f32_from_bits(regs[args[2]])
                regs[args[0]] = _u32(_fp_cmp(left, right, -1 if op.startswith("cmpl") else 1))
            elif op in ("cmpl-double", "cmpg-double"):
                left, right = _f64_from_bits(regs[args[1]]), _f64_from_bits(regs[args[2]])
                regs[args[0]] = _u32(_fp_cmp(left, right, -1 if op.startswith("cmpl") else 1))
            elif op == "int-to-float":
                regs[args[0]] = _f32_to_bits(float(_i32(regs[args[1]])))
            elif op == "int-to-double":
                regs[args[0]] = _f64_to_bits(float(_i32(regs[args[1]])))
            elif op == "long-to-float":
                regs[args[0]] = _f32_to_bits(float(_i64(regs[args[1]])))
            elif op == "long-to-double":
                regs[args[0]] = _f64_to_bits(float(_i64(regs[args[1]])))
            elif op == "float-to-int":
                value = _f32_from_bits(regs[args[1]])
                regs[args[0]] = _fp_to_int(value, 32)
            elif op == "double-to-int":
                value = _f64_from_bits(regs[args[1]])
                regs[args[0]] = _fp_to_int(value, 32)
            elif op == "float-to-long":
                value = _f32_from_bits(regs[args[1]])
                regs[args[0]] = _fp_to_int(value, 64)
            elif op == "double-to-long":
                value = _f64_from_bits(regs[args[1]])
                regs[args[0]] = _fp_to_int(value, 64)
            elif op == "float-to-double":
                regs[args[0]] = _f64_to_bits(_f32_from_bits(regs[args[1]]))
            elif op == "double-to-float":
                regs[args[0]] = _f32_to_bits(_f64_from_bits(regs[args[1]]))
            else:
                raise ValueError(f"the DEX evaluator does not implement {op!r}")
            pc = next_pc
        return regs

    def _binop(self, op, left, right):
        kind = op.split("/")[0]
        if kind.startswith("rsub"):
            left, right = right, left
            kind = "sub-int"
        long = kind.endswith("-long")
        signed = _i64 if long else _i32
        table = {
            "add": lambda: left + right,
            "sub": lambda: left - right,
            "mul": lambda: left * right,
            "div": lambda: _trunc_div(signed(left), signed(right)),
            "rem": lambda: signed(left) - _trunc_div(signed(left), signed(right)) * signed(right),
            "and": lambda: left & right,
            "or": lambda: left | right,
            "xor": lambda: left ^ right,
            "shl": lambda: left << (right & (63 if long else 31)),
            "shr": lambda: (_i64(left) if long else _i32(left)) >> (right & (63 if long else 31)),
            "ushr": lambda: (_u64(left) if long else _u32(left)) >> (right & (63 if long else 31)),
        }
        stem = kind.rsplit("-", 1)[0]
        if stem not in table:
            raise ValueError(f"the DEX evaluator does not implement {op!r}")
        divisor = _i64(right) if long else _i32(right)
        if stem in ("div", "rem") and divisor == 0:
            raise ValueError(f"{kind} by zero")
        value = table[stem]()
        return _u64(value) if long else _u32(value)

    def _float_binop(self, op, regs, args, width):
        stem = op.split("/")[0].split("-", 1)[0]
        if op.endswith("/2addr"):
            dest, right_name = args[0], args[1]
            left_bits, right_bits = regs[dest], regs[right_name]
        else:
            dest, left_name, right_name = args[0], args[1], args[2]
            left_bits, right_bits = regs[left_name], regs[right_name]
        decode = _f32_from_bits if width == 32 else _f64_from_bits
        encode = _f32_to_bits if width == 32 else _f64_to_bits
        left, right = decode(left_bits), decode(right_bits)
        regs[dest] = encode(_fp_arith(stem, left, right))


class PythonRunner(BytecodeRunner):
    family = "python"

    def execute(self, example):
        stack, locals_, heap, names = [], [0] * 16, [], {}
        for name, value in example.get("before", []):
            if name.startswith("stack["):
                index = int(name[6:-1])
                while len(stack) <= index:
                    stack.append(0)
                stack[index] = int(value, 0)
            elif name.startswith("local["):
                locals_[int(name[6:-1])] = int(value, 0)
            else:
                raise ValueError(f"unknown Python state {name!r}")
        stack = list(reversed(stack)) if stack else []

        def pop():
            if not stack:
                raise ValueError("Python stack underflow")
            return stack.pop()

        def binary(opname):
            b, a = pop(), pop()
            table = {
                "add": lambda: a + b, "subtract": lambda: a - b, "multiply": lambda: a * b,
                "and": lambda: a & b, "or": lambda: a | b, "xor": lambda: a ^ b,
                "lshift": lambda: a << b, "rshift": lambda: a >> b,
                "floor_divide": lambda: a // b, "modulo": lambda: a % b,
                "power": lambda: _exact(opname, a ** b),
            }
            if opname not in table:
                raise ValueError(f"the Python evaluator does not implement {opname!r}")
            if opname in ("floor_divide", "modulo") and b == 0:
                raise ValueError(f"{opname} by zero")
            stack.append(table[opname]())

        def obj(ref):
            if ref <= 0 or ref > len(heap):
                raise ValueError("missing Python container")
            return heap[ref - 1]

        def new(container):
            heap.append(container)
            return len(heap)

        def take(count):
            return [pop() for _ in range(count)][::-1]

        program, labels = _program(example["asm"])
        pc, steps = 0, 0
        while pc < len(program):
            steps += 1
            if steps > 4096:
                raise ValueError("Python step limit exceeded")
            op, operand = program[pc]
            next_pc = pc + 1
            if op in ("nop", "cache", "resume", "not_taken"):
                pass
            elif op in ("load_const", "load_small_int"):
                stack.append(_FALSY if operand == "None" else int(operand, 0))
            elif op in ("load_fast", "load_fast_borrow", "load_fast_check"):
                stack.append(locals_[int(operand, 0)])
            elif op == "store_fast":
                locals_[int(operand, 0)] = pop()
            elif op == "pop_top":
                pop()
            elif op in ("dup_top",) or (op == "copy" and (not operand or operand == "1")):
                stack.append(stack[-1])
            elif op == "copy":
                stack.append(stack[-int(operand, 0)])
            elif op == "dup_top_two":
                stack.extend(stack[-2:])
            elif op in ("rot_two", "swap") and (op == "rot_two" or not operand or operand == "2"):
                stack[-1], stack[-2] = stack[-2], stack[-1]
            elif op == "swap":
                depth = int(operand, 0)
                stack[-1], stack[-depth] = stack[-depth], stack[-1]
            elif op == "rot_three":
                stack[-1], stack[-2], stack[-3] = stack[-2], stack[-3], stack[-1]
            elif op == "rot_four":
                stack[-1], stack[-2], stack[-3], stack[-4] = (
                    stack[-2], stack[-3], stack[-4], stack[-1])
            elif op in ("binary_add",) or (op == "binary_op" and operand in ("", "0", "+")):
                binary("add")
            elif op in ("binary_subtract", "inplace_subtract"):
                binary("subtract")
            elif op in ("binary_multiply", "inplace_multiply"):
                binary("multiply")
            elif op in ("binary_and", "inplace_and"):
                binary("and")
            elif op in ("binary_or", "inplace_or"):
                binary("or")
            elif op in ("binary_xor", "inplace_xor"):
                binary("xor")
            elif op in ("binary_lshift", "inplace_lshift"):
                binary("lshift")
            elif op in ("binary_rshift", "inplace_rshift"):
                binary("rshift")
            elif op in ("binary_floor_divide", "inplace_floor_divide"):
                binary("floor_divide")
            elif op in ("binary_modulo", "inplace_modulo"):
                binary("modulo")
            elif op in ("binary_power", "inplace_power"):
                binary("power")
            elif op == "inplace_add":
                binary("add")
            elif op == "unary_negative":
                stack.append(-pop())
            elif op == "unary_invert":
                stack.append(~pop())
            elif op == "unary_not":
                stack.append(int(pop() == 0))
            elif op in ("unary_positive", "to_bool"):
                value = pop()
                stack.append(int(value != 0) if op == "to_bool" else value)
            elif op == "compare_op":
                b, a = pop(), pop()
                name = operand or "=="
                table = {"==": a == b, "!=": a != b, "<": a < b, "<=": a <= b,
                         ">": a > b, ">=": a >= b, "0": a < b, "1": a <= b,
                         "2": a == b, "3": a != b, "4": a > b, "5": a >= b}
                if name not in table:
                    raise ValueError(f"unknown compare_op {operand!r}")
                stack.append(int(table[name]))
            elif op in ("jump_forward", "jump_absolute", "jump_backward",
                        "jump_backward_no_interrupt"):
                next_pc = _target(operand, labels, pc)
            elif op in ("jump_if_false", "pop_jump_if_false",
                        "pop_jump_forward_if_false", "pop_jump_backward_if_false",
                        "jump_if_false_or_pop"):
                value = stack[-1] if op.startswith("jump_") else pop()
                if not value:
                    next_pc = _target(operand, labels, pc)
                elif op == "jump_if_false_or_pop":
                    pop()
            elif op in ("jump_if_true", "pop_jump_if_true",
                        "pop_jump_forward_if_true", "pop_jump_backward_if_true",
                        "jump_if_true_or_pop"):
                value = stack[-1] if op.startswith("jump_") else pop()
                if value:
                    next_pc = _target(operand, labels, pc)
                elif op == "jump_if_true_or_pop":
                    pop()
            elif op in ("return_value", "return_const"):
                if op == "return_const":
                    stack.append(int(operand, 0))
                break
            elif op == "load_fast_load_fast":
                first, second = [int(part, 0) for part in operand.replace(",", " ").split()]
                stack.append(locals_[first])
                stack.append(locals_[second])
            elif op == "load_fast_borrow_load_fast_borrow":
                first, second = [int(part, 0) for part in operand.replace(",", " ").split()]
                stack.append(locals_[first])
                stack.append(locals_[second])
            elif op == "store_fast_store_fast":
                first, second = [int(part, 0) for part in operand.replace(",", " ").split()]
                locals_[first] = pop()
                locals_[second] = pop()
            elif op == "store_fast_load_fast":
                first, second = [int(part, 0) for part in operand.replace(",", " ").split()]
                locals_[first] = pop()
                stack.append(locals_[second])
            elif op in ("pop_jump_if_none", "pop_jump_forward_if_none",
                        "pop_jump_backward_if_none"):
                if isinstance(pop(), _Falsy):
                    next_pc = _target(operand, labels, pc)
            elif op in ("pop_jump_if_not_none", "pop_jump_forward_if_not_none",
                        "pop_jump_backward_if_not_none"):
                if not isinstance(pop(), _Falsy):
                    next_pc = _target(operand, labels, pc)
            elif op in ("build_tuple", "build_list"):
                count = int(operand or "0", 0)
                items = [pop() for _ in range(count)]
                items.reverse()
                heap.append(items)
                stack.append(len(heap))
            elif op in ("unpack_sequence", "unpack_tuple", "unpack_list"):
                ref = pop()
                if ref <= 0 or ref > len(heap):
                    raise ValueError(f"{op} of a missing sequence")
                items = heap[ref - 1]
                count = int(operand or str(len(items)), 0)
                if len(items) != count:
                    raise ValueError(f"{op} expected {count} items")
                stack.extend(reversed(items))
            elif op == "binary_subscr":
                index, ref = pop(), pop()
                if isinstance(index, slice):
                    stack.append(new(obj(ref)[index]))
                else:
                    stack.append(obj(ref)[index])
            elif op == "store_subscr":
                index, ref, value = pop(), pop(), pop()
                if ref <= 0 or ref > len(heap):
                    raise ValueError("store_subscr of a missing sequence")
                heap[ref - 1][index] = value
            elif op == "get_len":
                ref = stack[-1]
                if ref <= 0 or ref > len(heap):
                    raise ValueError("get_len of a missing sequence")
                stack.append(len(heap[ref - 1]))
            elif op == "is_op":
                b, a = pop(), pop()
                holds = a == b
                if operand in ("1", "is not", "is_not"):
                    holds = not holds
                stack.append(int(holds))
            elif op == "contains_op":
                container, item = pop(), pop()
                if container <= 0 or container > len(heap):
                    raise ValueError("contains_op of a missing sequence")
                holds = item in heap[container - 1]
                if operand in ("1", "not in"):
                    holds = not holds
                stack.append(int(holds))
            elif op == "rot_n":
                depth = int(operand, 0)
                item = stack.pop()
                stack.insert(len(stack) - depth + 1, item)
            elif op in ("binary_true_divide", "inplace_true_divide",
                        "binary_divide", "inplace_divide"):
                right, left = pop(), pop()
                if right == 0:
                    raise ValueError(f"{op} by zero")
                value = left / right
                if value != int(value):
                    raise ValueError(f"{op} of a non-integral result")
                stack.append(int(value))
            elif op == "build_set":
                count = int(operand or "0", 0)
                items = [pop() for _ in range(count)]
                items.reverse()
                unique = []
                for item in items:
                    if item not in unique:
                        unique.append(item)
                heap.append(unique)
                stack.append(len(heap))
            elif op == "build_map":
                count = int(operand or "0", 0)
                mapping = {}
                pairs = []
                for _ in range(count):
                    value, key = pop(), pop()
                    pairs.append((key, value))
                for key, value in reversed(pairs):
                    mapping[key] = value
                heap.append(mapping)
                stack.append(len(heap))
            elif op == "list_append":
                value = pop()
                ref = stack[-int(operand, 0)]
                if ref <= 0 or ref > len(heap) or not isinstance(heap[ref - 1], list):
                    raise ValueError("list_append of a missing list")
                heap[ref - 1].append(value)
            elif op == "set_add":
                value = pop()
                ref = stack[-int(operand, 0)]
                if ref <= 0 or ref > len(heap) or not isinstance(heap[ref - 1], list):
                    raise ValueError("set_add of a missing set")
                if value not in heap[ref - 1]:
                    heap[ref - 1].append(value)
            elif op == "map_add":
                value, key = pop(), pop()
                ref = stack[-int(operand, 0)]
                if ref <= 0 or ref > len(heap) or not isinstance(heap[ref - 1], dict):
                    raise ValueError("map_add of a missing dict")
                heap[ref - 1][key] = value
            elif op == "delete_subscr":
                index, ref = pop(), pop()
                if ref <= 0 or ref > len(heap):
                    raise ValueError("delete_subscr of a missing container")
                container = heap[ref - 1]
                if isinstance(container, dict):
                    del container[index]
                else:
                    del container[index]
            elif op == "build_slice":
                stack.append(slice(*take(int(operand or "2", 0))))
            elif op.startswith("slice+"):
                kind = int(op[-1])
                stop = pop() if kind & 2 else None
                start = pop() if kind & 1 else None
                stack.append(new(obj(pop())[start:stop]))
            elif op == "list_extend":
                items = obj(pop())
                obj(stack[-int(operand, 0)]).extend(items)
            elif op == "set_update":
                items = obj(pop())
                target = obj(stack[-int(operand, 0)])
                target.extend(item for item in dict.fromkeys(items) if item not in target)
            elif op in ("dict_update", "dict_merge"):
                items = obj(pop())
                target = obj(stack[-int(operand, 0)])
                if op == "dict_merge" and target.keys() & items.keys():
                    raise ValueError("dict_merge of a duplicate key")
                target.update(items)
            elif op == "store_map":
                key, value = pop(), pop()
                obj(stack[-1])[key] = value
            elif op == "build_const_key_map":
                keys = obj(pop())
                stack.append(new(dict(zip(keys, take(int(operand, 0))))))
            elif op in ("build_list_unpack", "build_tuple_unpack", "build_set_unpack"):
                items = [item for ref in take(int(operand, 0)) for item in obj(ref)]
                stack.append(new(list(dict.fromkeys(items)) if op == "build_set_unpack" else items))
            elif op == "build_map_unpack":
                merged = {}
                for ref in take(int(operand, 0)):
                    merged.update(obj(ref))
                stack.append(new(merged))
            elif op == "dup_topx":
                stack.extend(stack[-int(operand, 0):])
            elif op == "unpack_ex":
                count = int(operand, 0)
                head, tail = count & 0xFF, count >> 8
                items = obj(pop())
                if len(items) < head + tail:
                    raise ValueError("unpack_ex of too few items")
                end = len(items) - tail
                stack.extend(reversed(items[end:]))
                stack.append(new(items[head:end]))
                stack.extend(reversed(items[:head]))
            elif op in ("match_sequence", "match_mapping"):
                wanted = list if op == "match_sequence" else dict
                stack.append(int(isinstance(obj(stack[-1]), wanted)))
            elif op in ("load_global", "load_name", "load_local"):
                stack.append(names[operand])
            elif op in ("store_global", "store_name"):
                names[operand] = pop()
            elif op == "binary_slice":
                stop, start, ref = pop(), pop(), pop()
                if ref <= 0 or ref > len(heap):
                    raise ValueError("binary_slice of a missing sequence")
                heap.append(list(heap[ref - 1][start:stop]))
                stack.append(len(heap))
            elif op == "list_to_tuple":
                ref = pop()
                if ref <= 0 or ref > len(heap):
                    raise ValueError("list_to_tuple of a missing list")
                heap.append(list(heap[ref - 1]))
                stack.append(len(heap))
            elif op in ("get_iter", "get_yield_from_iter"):
                ref = pop()
                if ref <= 0 or ref > len(heap):
                    raise ValueError(f"{op} of a missing sequence")
                heap.append(["iter", list(heap[ref - 1]), 0])
                stack.append(len(heap))
            elif op == "for_iter":
                ref = stack[-1]
                if ref <= 0 or ref > len(heap) or heap[ref - 1][0] != "iter":
                    raise ValueError("for_iter of a missing iterator")
                _kind, items, index = heap[ref - 1]
                if index >= len(items):
                    pop()
                    next_pc = _target(operand, labels, pc)
                else:
                    heap[ref - 1][2] = index + 1
                    stack.append(items[index])
            else:
                raise ValueError(f"the Python evaluator does not implement {op!r}")
            pc = next_pc
        top_first = list(reversed(stack))
        state = {f"stack[{i}]": value for i, value in enumerate(top_first)}
        state.update({f"local[{i}]": value for i, value in enumerate(locals_)})
        return state


class RegisterRunner(BytecodeRunner):
    def execute_ops(self, example, apply):
        regs = {f"r{i}": 0 for i in range(16)}
        constants = {}
        for name, value in example.get("before", []):
            if name.startswith("k"):
                constants[name] = int(value, 0)
            elif name in regs or name.startswith("r"):
                regs[name] = int(value, 0)
            else:
                raise ValueError(f"unknown register state {name!r}")
        program, labels = _program(example["asm"])
        pc, steps = 0, 0
        while pc < len(program):
            steps += 1
            if steps > 4096:
                raise ValueError(f"{self.family} step limit exceeded")
            next_pc = apply(program[pc], regs, constants, labels, pc)
            pc = pc + 1 if next_pc is None else next_pc
        regs.update(constants)
        return regs


def _lua_arith(op, kind, left, right):
    if kind in ("div", "idiv", "mod") and right == 0:
        raise ValueError(f"{op} by zero")
    if kind == "add":
        return left + right
    if kind == "sub":
        return left - right
    if kind == "mul":
        return left * right
    if kind == "mod":
        return left % right
    if kind == "idiv":
        return left // right
    if kind == "div":
        return _exact(op, left / right)
    if kind == "pow":
        return _exact(op, left ** right)
    if kind == "band":
        return left & right
    if kind == "bor":
        return left | right
    if kind == "bxor":
        return left ^ right
    if kind in ("shl", "shr"):
        count = right if kind == "shl" else -right
        if abs(count) >= 64:
            return 0
        return _i64(_u64(left) << count if count >= 0 else _u64(left) >> -count)
    raise ValueError(f"unknown arithmetic {op!r}")


def _lua_compare(kind, left, right):
    return {"eq": left == right, "ne": left != right, "lt": left < right,
            "le": left <= right, "gt": left > right, "ge": left >= right}[kind]


def _lua_bool(value):
    return 1 if value else _FALSY


def _in_range(index, limit, step):
    return index <= limit if step > 0 else index >= limit


def _reg(name, offset):
    return f"r{int(name[1:]) + offset}"


class _Tables:
    def __init__(self):
        self.items = []

    def new(self):
        self.items.append({})
        return 0x1000 + len(self.items)

    def __getitem__(self, ref):
        if not 0x1000 < ref <= 0x1000 + len(self.items):
            raise ValueError(f"{ref:#x} is not a table")
        return self.items[ref - 0x1001]


_LUA_ARITH = ("add", "sub", "mul", "mod", "pow", "div", "idiv", "band", "bor", "bxor", "shl", "shr")


class LuaRunner(RegisterRunner):
    family = "lua"

    def execute(self, example):
        tables, scopes = _Tables(), {"global": {}, "upval": {}}

        def apply(item, regs, constants, labels, pc):
            op, operand = item
            args = _args(operand)
            if op == "move":
                regs[args[0]] = regs[args[1]]
            elif op in ("loadk", "loadkx"):
                regs[args[0]] = constants[args[1]]
            elif op in ("loadi", "loadf"):
                regs[args[0]] = int(args[1], 0)
            elif op in _LUA_ARITH:
                regs[args[0]] = _lua_arith(op, op, regs[args[1]], regs[args[2]])
            elif op.endswith("k") and op[:-1] in _LUA_ARITH:
                regs[args[0]] = _lua_arith(op, op[:-1], regs[args[1]], constants[args[2]])
            elif op in ("addi", "shri"):
                regs[args[0]] = _lua_arith(op, op[:-1], regs[args[1]], int(args[2], 0))
            elif op == "shli":
                regs[args[0]] = _lua_arith(op, "shl", int(args[2], 0), regs[args[1]])
            elif op == "unm":
                regs[args[0]] = -regs[args[1]]
            elif op == "bnot":
                regs[args[0]] = ~regs[args[1]]
            elif op == "not":
                regs[args[0]] = _lua_bool(not _truthy(regs[args[1]]))
            elif op in ("loadtrue", "loadfalse", "loadnil"):
                regs[args[0]] = _lua_bool(op == "loadtrue")
            elif op == "lfalseskip":
                regs[args[0]] = _FALSY
                return pc + 2
            elif op == "loadbool":
                regs[args[0]] = _lua_bool(int(args[1], 0))
                if len(args) > 2 and int(args[2], 0):
                    return pc + 2
            elif op == "jmp":
                return _target(operand, labels, pc)
            elif op in ("eq", "lt", "le", "eqi", "lti", "lei", "gti", "gei", "eqk"):
                if op == "eqk":
                    right = constants[args[1]]
                elif op.endswith("i"):
                    right = int(args[1], 0)
                else:
                    right = regs[args[1]]
                if _lua_compare(op[:2], regs[args[0]], right) != bool(int(args[2], 0)):
                    return pc + 2
            elif op == "test":
                if _truthy(regs[args[0]]) != bool(int(args[1], 0)):
                    return pc + 2
            elif op == "testset":
                if _truthy(regs[args[1]]) != bool(int(args[2], 0)):
                    return pc + 2
                regs[args[0]] = regs[args[1]]
            elif op in ("return", "return0", "return1"):
                return 10**9
            elif op == "newtable":
                regs[args[0]] = tables.new()
            elif op in ("gettable", "geti", "getfield"):
                key = int(args[2], 0) if op == "geti" else _rk(args[2], regs, constants)
                regs[args[0]] = tables[regs[args[1]]].get(key, _FALSY)
            elif op in ("settable", "seti", "setfield"):
                key = int(args[1], 0) if op == "seti" else _rk(args[1], regs, constants)
                tables[regs[args[0]]][key] = _rk(args[2], regs, constants)
            elif op == "setlist":
                for index in range(1, int(args[1], 0) + 1):
                    tables[regs[args[0]]][index] = regs[_reg(args[0], index)]
            elif op == "len":
                regs[args[0]] = _table_len(tables[regs[args[1]]])
            elif op in ("getglobal", "getupval"):
                regs[args[0]] = scopes[op[3:]].get(args[1], _FALSY)
            elif op in ("setglobal", "setupval"):
                scopes[op[3:]][args[1]] = regs[args[0]]
            else:
                raise ValueError(f"the Lua evaluator does not implement {op!r}")
            return None
        return self.execute_ops(example, apply)


def _luajit_primitive(text):
    return _lua_bool(int(text, 0) == 2)


class LuaJitRunner(RegisterRunner):
    family = "luajit"

    def execute(self, example):
        tables, globals_, upvalues = _Tables(), {}, {}

        def apply(item, regs, constants, labels, pc):
            op, operand = item
            args = _args(operand)
            arith = re.fullmatch(r"(add|sub|mul|div|mod)(vv|vn|nv)", op)
            if op == "mov":
                regs[args[0]] = regs[args[1]]
            elif op in ("kshort", "knum"):
                regs[args[0]] = int(args[1], 0)
            elif op == "kpri":
                regs[args[0]] = _luajit_primitive(args[1])
            elif arith:
                kind, form = arith.groups()
                right = regs[args[1]] if form == "nv" else _rk(args[2], regs, constants)
                left = _rk(args[2], regs, constants) if form == "nv" else regs[args[1]]
                regs[args[0]] = _lua_arith(op, kind, left, right)
            elif op == "pow":
                regs[args[0]] = _lua_arith(op, "pow", regs[args[1]], regs[args[2]])
            elif op in ("band", "bor", "bxor", "bshl", "bshr", "bsar"):
                a, b = _i32(regs[args[1]]), _i32(regs[args[2]])
                count = b & 31
                regs[args[0]] = _i32({"band": a & b, "bor": a | b, "bxor": a ^ b,
                                      "bshl": a << count, "bshr": _u32(a) >> count,
                                      "bsar": a >> count}[op])
            elif op == "unm":
                regs[args[0]] = -regs[args[1]]
            elif op == "bnot":
                regs[args[0]] = _i32(~regs[args[1]])
            elif op == "not":
                regs[args[0]] = _lua_bool(not _truthy(regs[args[1]]))
            elif op == "knil":
                for index in range(int(args[0][1:]), int(args[1][1:]) + 1):
                    regs[f"r{index}"] = _FALSY
            elif op == "jmp":
                return _target(operand, labels, pc)
            elif op in ("iseqv", "isnev", "islt", "isge", "isle", "isgt", "iseqn", "isnen"):
                holds = _lua_compare(op[2:4], regs[args[0]], _rk(args[1], regs, constants))
                return None if holds else pc + 2
            elif op in ("ist", "isf"):
                return None if _truthy(regs[args[0]]) == (op == "ist") else pc + 2
            elif op in ("istc", "isfc"):
                if _truthy(regs[args[1]]) != (op == "istc"):
                    return pc + 2
                regs[args[0]] = regs[args[1]]
            elif op in ("fori", "forl"):
                base = args[0]
                index = regs[base]
                limit, step = regs[_reg(base, 1)], regs[_reg(base, 2)]
                if op == "forl":
                    index += step
                    regs[base] = index
                inside = _in_range(index, limit, step)
                if inside:
                    regs[_reg(base, 3)] = index
                if inside == (op == "forl"):
                    return _target(args[1], labels, pc)
            elif op in ("ret", "ret0", "ret1"):
                return 10**9
            elif op == "tnew":
                regs[args[0]] = tables.new()
            elif op in ("tgetb", "tgetv", "tgetr", "tgets"):
                key = args[2] if op == "tgets" else _rk(args[2], regs, constants)
                regs[args[0]] = tables[regs[args[1]]].get(key, _FALSY)
            elif op in ("tsetb", "tsetv", "tsetr", "tsets"):
                key = args[2] if op == "tsets" else _rk(args[2], regs, constants)
                tables[regs[args[1]]][key] = regs[args[0]]
            elif op == "len":
                regs[args[0]] = _table_len(tables[regs[args[1]]])
            elif op == "gget":
                regs[args[0]] = globals_.get(args[1], _FALSY)
            elif op == "gset":
                globals_[args[1]] = regs[args[0]]
            elif op == "uget":
                regs[args[0]] = upvalues.get(args[1], _FALSY)
            elif op in ("usetv", "usetn"):
                upvalues[args[0]] = _rk(args[1], regs, constants)
            else:
                raise ValueError(f"the LuaJIT evaluator does not implement {op!r}")
            return None
        return self.execute_ops(example, apply)


_LUAU_ARITH = ("add", "sub", "mul", "div", "idiv", "mod", "pow")
_LUAU_JUMPS = {"jumpifeq": ("eq", True), "jumpifnoteq": ("eq", False),
               "jumpiflt": ("lt", True), "jumpifle": ("le", True),
               "jumpifnotlt": ("lt", False), "jumpifnotle": ("le", False),
               "jumpifeqk": ("eq", True), "jumpifnoteqk": ("eq", False),
               "jumpxeqkn": ("eq", True)}


class LuauRunner(RegisterRunner):
    family = "luau"

    def execute(self, example):
        tables, scopes = _Tables(), {"global": {}, "upval": {}}

        def apply(item, regs, constants, labels, pc):
            op, operand = item
            args = _args(operand)
            if op == "move":
                regs[args[0]] = regs[args[1]]
            elif op == "loadn":
                regs[args[0]] = int(args[1], 0)
            elif op == "nop":
                pass
            elif op in ("loadk", "loadkx"):
                regs[args[0]] = constants[args[1]]
            elif op == "loadnil":
                regs[args[0]] = _FALSY
            elif op == "loadb":
                regs[args[0]] = _lua_bool(int(args[1], 0))
                if len(args) > 2:
                    return pc + 1 + int(args[2], 0)
            elif op in _LUAU_ARITH:
                regs[args[0]] = _lua_arith(op, op, regs[args[1]], regs[args[2]])
            elif op.endswith("k") and op[:-1] in _LUAU_ARITH:
                regs[args[0]] = _lua_arith(op, op[:-1], regs[args[1]], constants[args[2]])
            elif op in ("subrk", "divrk"):
                regs[args[0]] = _lua_arith(op, op[:-2], constants[args[1]], regs[args[2]])
            elif op in ("and", "andk", "or", "ork"):
                left, right = regs[args[1]], _rk(args[2], regs, constants)
                keep = _truthy(left) == op.startswith("or")
                regs[args[0]] = left if keep else right
            elif op == "minus":
                regs[args[0]] = -regs[args[1]]
            elif op == "not":
                regs[args[0]] = _lua_bool(not _truthy(regs[args[1]]))
            elif op in ("jump", "jumpback", "jumpx"):
                return _target(operand, labels, pc)
            elif op in ("jumpif", "jumpifnot"):
                if _truthy(regs[args[0]]) == (op == "jumpif"):
                    return _target(args[1], labels, pc)
            elif op in _LUAU_JUMPS:
                kind, wanted = _LUAU_JUMPS[op]
                right = _rk(args[1], regs, constants)
                if _lua_compare(kind, regs[args[0]], right) == wanted:
                    return _target(args[2], labels, pc)
            elif op in ("fornprep", "fornloop"):
                limit, step = regs[args[0]], regs[_reg(args[0], 1)]
                counter = _reg(args[0], 2)
                if op == "fornloop":
                    regs[counter] += step
                if _in_range(regs[counter], limit, step) == (op == "fornloop"):
                    return _target(args[1], labels, pc)
            elif op == "return":
                return 10**9
            elif op == "newtable":
                regs[args[0]] = tables.new()
            elif op in ("gettable", "gettablen", "gettableks",
                        "settable", "settablen", "settableks"):
                table = tables[regs[args[1]]]
                if op.endswith("n"):
                    key = int(args[2], 0) + 1
                else:
                    key = args[2] if op.endswith("ks") else regs[args[2]]
                if op.startswith("get"):
                    regs[args[0]] = table.get(key, _FALSY)
                else:
                    table[key] = regs[args[0]]
            elif op == "setlist":
                count, first = int(args[2], 0) - 1, int(args[3], 0)
                for index in range(count):
                    tables[regs[args[0]]][first + index] = regs[_reg(args[1], index)]
            elif op == "length":
                regs[args[0]] = _table_len(tables[regs[args[1]]])
            elif op in ("getglobal", "getupval"):
                regs[args[0]] = scopes[op[3:]].get(args[1], _FALSY)
            elif op in ("setglobal", "setupval"):
                scopes[op[3:]][args[1]] = regs[args[0]]
            else:
                raise ValueError(f"the Luau evaluator does not implement {op!r}")
            return None
        return self.execute_ops(example, apply)


class LuaStackRunner(BytecodeRunner):
    family = "luastack"

    def execute(self, example):
        stack, locals_, constants, tables, globals_ = [], [0] * 16, {}, _Tables(), {}
        for name, value in example.get("before", []):
            if name.startswith("stack["):
                index = int(name[6:-1])
                while len(stack) <= index:
                    stack.append(0)
                stack[index] = int(value, 0)
            elif name.startswith("local["):
                locals_[int(name[6:-1])] = int(value, 0)
            elif name.startswith("k"):
                constants[name] = int(value, 0)
            else:
                raise ValueError(f"unknown classic Lua state {name!r}")
        stack = list(reversed(stack)) if stack else []

        def pop():
            if not stack:
                raise ValueError("classic Lua stack underflow")
            return stack.pop()

        def take(count):
            return [pop() for _ in range(count)][::-1]

        program, labels = _program(example["asm"])
        pc, steps = 0, 0
        while pc < len(program):
            steps += 1
            if steps > 4096:
                raise ValueError("classic Lua step limit exceeded")
            op, operand = program[pc]
            next_pc = pc + 1
            short = re.fullmatch(r"(pushlocal|setlocal|storelocal|pushconstant|"
                                 r"getglobal|setglobal)(\d)", op)
            if short:
                op, operand = short.groups()
            stem = op[:-1] if op.endswith("w") else op
            arith = {"addop": "add", "subop": "sub", "multop": "mul", "mult": "mul",
                     "divop": "div", "powop": "pow"}.get(op, op)
            if re.fullmatch(r"push(number)?[0-2]", op):
                stack.append(int(op[-1]))
            elif op in ("pushbyte", "pushword", "pushint", "pushnum",
                        "pushnumber", "pushnumberw"):
                stack.append(int(operand, 0))
            elif op in ("pushnumberneg", "pushnumbernegw", "pushnegnum"):
                stack.append(-int(operand, 0))
            elif op in ("pushnil", "pushnil0"):
                stack.append(_FALSY)
            elif op == "pushniljmp":
                stack.append(_FALSY)
                next_pc = pc + 2
            elif op in ("pop0", "pop1", "pop"):
                take(2 if op == "pop1" else 1)
            elif arith in ("add", "sub", "mul", "div", "pow"):
                b, a = pop(), pop()
                stack.append(_lua_arith(op, arith, a, b))
            elif op in ("minus", "minusop"):
                stack.append(-pop())
            elif op in ("not", "notop"):
                stack.append(_lua_bool(not _truthy(pop())))
            elif op in ("eqop", "neqop", "leop", "ltop", "geop", "gtop"):
                b, a = pop(), pop()
                kind = "ne" if op == "neqop" else op[:2]
                stack.append(_lua_bool(_lua_compare(kind, a, b)))
            elif op in ("pushlocal", "getlocal"):
                stack.append(locals_[int(operand, 0)])
            elif op in ("setlocal", "storelocal"):
                locals_[int(operand, 0)] = pop()
            elif stem == "pushconstant":
                stack.append(constants[f"k{operand}"])
            elif stem in ("getglobal", "pushglobal"):
                stack.append(globals_.get(operand, _FALSY))
            elif stem in ("setglobal", "storeglobal"):
                globals_[operand] = pop()
            elif stem in ("jmp", "upjmp"):
                next_pc = _target(operand, labels, pc)
            elif stem in ("jmpt", "jmpf", "iffjmp", "iffupjmp", "iftupjmp"):
                wanted = stem in ("jmpt", "iftupjmp")
                if _truthy(pop()) == wanted:
                    next_pc = _target(operand, labels, pc)
            elif stem in ("jmponf", "jmpont", "onfjmp", "ontjmp"):
                wanted = stem in ("jmpont", "ontjmp")
                if _truthy(stack[-1]) == wanted:
                    next_pc = _target(operand, labels, pc)
                else:
                    pop()
            elif op in ("jmpeq", "jmpne", "jmplt", "jmpgt", "jmple", "jmpge"):
                b, a = pop(), pop()
                if _lua_compare(op[3:], a, b):
                    next_pc = _target(operand, labels, pc)
            elif op in ("return", "retcode", "retcode0", "endcode", "end"):
                break
            elif op in ("createtable", "createarray", "createarray0",
                        "createarray1", "createarrayw"):
                stack.append(tables.new())
            elif op in ("gettable", "pushindexed"):
                key, table = pop(), pop()
                stack.append(tables[table].get(key, _FALSY))
            elif op == "getindexed":
                stack.append(tables[pop()].get(locals_[int(operand, 0)], _FALSY))
            elif op in ("settable0", "settablepop", "storeindexed0"):
                value, key, table = pop(), pop(), pop()
                tables[table][key] = value
            elif op in ("settable", "storeindexed"):
                value = pop()
                depth = len(stack) - 2 - int(operand, 0)
                tables[stack[depth]][stack[depth + 1]] = value
            elif op in ("setlist", "setlistw", "setlist0", "storelist", "storelist0"):
                parts = [int(part, 0) for part in _args(operand)]
                block = 0 if op.endswith("0") else parts[0] * (40 if op == "storelist" else 64)
                values = take(parts[-1])
                for index, value in enumerate(values, 1):
                    tables[stack[-1]][block + index] = value
            elif op in ("setmap0", "storemap"):
                pairs = take(2 * (1 if op == "setmap0" else int(operand, 0)))
                tables[stack[-1]].update(zip(pairs[0::2], pairs[1::2]))
            elif op == "addi":
                stack.append(pop() + int(operand, 0))
            elif op in ("setline", "setlinew", "checkstack"):
                pass
            else:
                raise ValueError(
                    f"the classic Lua evaluator does not implement {op!r}")
            pc = next_pc
        top_first = list(reversed(stack))
        state = {f"stack[{i}]": value for i, value in enumerate(top_first)}
        state.update({f"local[{i}]": value for i, value in enumerate(locals_)})
        return state


def _apply_wasm_extra(op, operand, stack, pop, mem_read, mem_write):
    """Handle WASM float, SIMD and reference operations the integer core does not."""
    def push(value):
        stack.append(value)

    if op in ("f32.const", "f64.const"):
        push(_f32_to_bits(_parse_float(operand)) if op.startswith("f32")
             else _f64_to_bits(_parse_float(operand)))
        return True
    if op in ("f32.add", "f32.sub", "f32.mul", "f32.div",
              "f64.add", "f64.sub", "f64.mul", "f64.div"):
        decode = _f32_from_bits if op.startswith("f32") else _f64_from_bits
        encode = _f32_to_bits if op.startswith("f32") else _f64_to_bits
        right, left = decode(pop()), decode(pop())
        kind = op.split(".", 1)[1]
        value = _fp_arith(kind, left, right)
        push(encode(value))
        return True
    if op in ("f32.abs", "f64.abs", "f32.neg", "f64.neg", "f32.sqrt", "f64.sqrt",
              "f32.ceil", "f64.ceil", "f32.floor", "f64.floor",
              "f32.trunc", "f64.trunc", "f32.nearest", "f64.nearest"):
        decode = _f32_from_bits if op.startswith("f32") else _f64_from_bits
        encode = _f32_to_bits if op.startswith("f32") else _f64_to_bits
        value = decode(pop())
        kind = op.split(".", 1)[1]
        if kind == "abs":
            value = abs(value)
        elif kind == "neg":
            value = -value
        elif kind == "sqrt":
            value = math.sqrt(value)
        elif kind == "ceil":
            value = math.ceil(value)
        elif kind == "floor":
            value = math.floor(value)
        elif kind == "trunc":
            value = math.trunc(value)
        else:
            value = float(round(value))
        push(encode(value))
        return True
    if op in ("f32.min", "f32.max", "f64.min", "f64.max",
              "f32.copysign", "f64.copysign"):
        decode = _f32_from_bits if op.startswith("f32") else _f64_from_bits
        encode = _f32_to_bits if op.startswith("f32") else _f64_to_bits
        right, left = decode(pop()), decode(pop())
        kind = op.split(".", 1)[1]
        if kind == "min":
            value = left if left < right else right
        elif kind == "max":
            value = left if left > right else right
        else:
            value = math.copysign(left, right)
        push(encode(value))
        return True
    if op in ("f32.eq", "f32.ne", "f32.lt", "f32.gt", "f32.le", "f32.ge",
              "f64.eq", "f64.ne", "f64.lt", "f64.gt", "f64.le", "f64.ge"):
        decode = _f32_from_bits if op.startswith("f32") else _f64_from_bits
        right, left = decode(pop()), decode(pop())
        kind = op.split(".", 1)[1]
        holds = {"eq": left == right, "ne": left != right, "lt": left < right,
                 "gt": left > right, "le": left <= right, "ge": left >= right}[kind]
        push(int(holds))
        return True
    if op in ("i32.trunc_f32_s", "i32.trunc_f32_u", "i32.trunc_f64_s", "i32.trunc_f64_u",
              "i64.trunc_f32_s", "i64.trunc_f32_u", "i64.trunc_f64_s", "i64.trunc_f64_u",
              "i32.trunc_sat_f32_s", "i32.trunc_sat_f32_u", "i32.trunc_sat_f64_s",
              "i32.trunc_sat_f64_u", "i64.trunc_sat_f32_s", "i64.trunc_sat_f32_u",
              "i64.trunc_sat_f64_s", "i64.trunc_sat_f64_u"):
        decode = _f32_from_bits if "f32" in op else _f64_from_bits
        value = decode(pop())
        if math.isnan(value):
            if "sat" not in op:
                raise ValueError(f"{op} of NaN")
            push(0)
            return True
        width = 32 if op.startswith("i32") else 64
        signed = op.endswith("_s")
        if "sat" not in op:
            low, high = ((-(1 << (width - 1)), 1 << (width - 1)) if signed else (0, 1 << width))
            if math.isinf(value) or not low <= math.trunc(value) < high:
                raise ValueError(f"{op} overflow")
        push(_fp_to_int(value, width, signed))
        return True
    if op in ("f32.convert_i32_s", "f32.convert_i32_u", "f32.convert_i64_s",
              "f32.convert_i64_u", "f64.convert_i32_s", "f64.convert_i32_u",
              "f64.convert_i64_s", "f64.convert_i64_u"):
        raw = pop()
        if op.endswith("_s"):
            raw = _i32(raw) if "i32" in op else _i64(raw)
        encode = _f32_to_bits if op.startswith("f32") else _f64_to_bits
        push(encode(float(raw)))
        return True
    if op == "f32.demote_f64":
        push(_f32_to_bits(_f64_from_bits(pop())))
        return True
    if op == "f64.promote_f32":
        push(_f64_to_bits(_f32_from_bits(pop())))
        return True
    if op in ("i32.reinterpret_f32", "i64.reinterpret_f64",
              "f32.reinterpret_i32", "f64.reinterpret_i64"):
        push(pop())
        return True
    if op in ("f32.load", "f64.load", "f32.store", "f64.store"):
        if op.endswith("load"):
            address = pop() + (int(operand, 0) if operand else 0)
            width = 4 if op.startswith("f32") else 8
            push(int.from_bytes(mem_read(address, width), "little"))
        else:
            value, address = pop(), pop()
            width = 4 if op.startswith("f32") else 8
            mem_write(address, (value & ((1 << (8 * width)) - 1)).to_bytes(width, "little"))
        return True
    if op in ("v128.load", "v128.store"):
        if op == "v128.load":
            address = pop()
            push(int.from_bytes(mem_read(address, 16), "little"))
        else:
            value, address = pop(), pop()
            mem_write(address, (value & ((1 << 128) - 1)).to_bytes(16, "little"))
        return True
    if op.startswith("v128.load") and op.endswith("_splat"):
        width = int(op[len("v128.load"):-len("_splat")]) // 8
        address = pop()
        lane = int.from_bytes(mem_read(address, width), "little")
        push(_pack([lane] * (16 // width), width * 8))
        return True
    if op.startswith("v128.load") and (op.endswith("_zero") or "x" in op[10:]):
        address = pop()
        if op.endswith("_zero"):
            width = 4 if "32" in op else 8
            lane = int.from_bytes(mem_read(address, width), "little")
            push(lane)
            return True
        # v128.load8x8_s / _u, load16x4_*, load32x2_*
        parts = op[len("v128.load"):]
        signed = parts.endswith("_s")
        body = parts[:-2]
        src_bits, lanes = body.split("x")
        src_width = int(src_bits)
        count = int(lanes)
        raw = mem_read(address, (src_width // 8) * count)
        out = []
        dest_width = src_width * 2
        for index in range(count):
            chunk = int.from_bytes(raw[index * (src_width // 8):(index + 1) * (src_width // 8)], "little")
            if signed:
                chunk = _signed_lane(chunk, src_width) & ((1 << dest_width) - 1)
            out.append(chunk)
        push(_pack(out, dest_width))
        return True
    if op.startswith("v128.load") and op.endswith("_lane"):
        width = int(op[len("v128.load"):-len("_lane")]) // 8
        lane = int(operand.split()[-1], 0) if operand else 0
        vector, address = pop(), pop()
        lanes = _lanes(vector, width * 8)
        lanes[lane] = int.from_bytes(mem_read(address, width), "little")
        push(_pack(lanes, width * 8))
        return True
    if op.startswith("v128.store") and op.endswith("_lane"):
        width = int(op[len("v128.store"):-len("_lane")]) // 8
        lane = int(operand.split()[-1], 0) if operand else 0
        vector, address = pop(), pop()
        value = _lanes(vector, width * 8)[lane]
        mem_write(address, value.to_bytes(width, "little"))
        return True
    if op.startswith("i32x4.trunc_sat_"):
        wide = "f64x2" in op
        decode = _f64_from_bits if wide else _f32_from_bits
        signed = "_s" in op[len("i32x4.trunc_sat"):]
        push(_pack([_fp_to_int(decode(bits), 32, signed)
                    for bits in _lanes(pop(), 64 if wide else 32)], 32))
        return True
    if op == "ref.i31":
        push((pop() & 0x7FFFFFFF) | (1 << 32))
        return True
    if op in ("i31.get_s", "i31.get_u"):
        ref = pop()
        if not ref:
            raise ValueError(f"{op} of a null reference")
        push(_u32(_narrow(ref, 31, op.endswith("_s"))))
        return True
    if op == "i32x4.dot_i16x8_s":
        right, left = _lanes(pop(), 16), _lanes(pop(), 16)
        out = []
        for index in range(0, 8, 2):
            out.append((_signed_lane(left[index], 16) * _signed_lane(right[index], 16) +
                        _signed_lane(left[index + 1], 16) * _signed_lane(right[index + 1], 16))
                       & 0xFFFFFFFF)
        push(_pack(out, 32))
        return True
    if op == "i16x8.q15mulr_sat_s":
        right, left = _lanes(pop(), 16), _lanes(pop(), 16)
        out = []
        for a, b in zip(left, right):
            product = _signed_lane(a, 16) * _signed_lane(b, 16)
            out.append(_sat_s((product + 0x4000) >> 15, 16))
        push(_pack(out, 16))
        return True
    if op.split(".", 1)[0] in ("f32x4", "f64x2"):
        kind, stem = op.split(".", 1)
        width = 32 if kind == "f32x4" else 64
        decode = _f32_from_bits if width == 32 else _f64_from_bits
        encode = _f32_to_bits if width == 32 else _f64_to_bits
        lanes = 128 // width
        if stem == "splat":
            push(_pack([pop() & ((1 << width) - 1)] * lanes, width))
            return True
        if stem in ("extract_lane",):
            push(_lanes(pop(), width)[int(operand, 0)])
            return True
        if stem == "replace_lane":
            value, vector = pop(), pop()
            items = _lanes(vector, width)
            items[int(operand, 0)] = value & ((1 << width) - 1)
            push(_pack(items, width))
            return True
        if stem in ("abs", "neg", "sqrt", "ceil", "floor", "trunc", "nearest"):
            items = []
            for bits in _lanes(pop(), width):
                value = decode(bits)
                if stem == "abs":
                    value = abs(value)
                elif stem == "neg":
                    value = -value
                elif stem == "sqrt":
                    value = math.sqrt(value)
                elif stem == "ceil":
                    value = math.ceil(value)
                elif stem == "floor":
                    value = math.floor(value)
                elif stem == "trunc":
                    value = math.trunc(value)
                else:
                    value = float(round(value))
                items.append(encode(value))
            push(_pack(items, width))
            return True
        if stem in ("add", "sub", "mul", "div", "min", "max", "pmin", "pmax",
                    "eq", "ne", "lt", "gt", "le", "ge"):
            right = [decode(bits) for bits in _lanes(pop(), width)]
            left = [decode(bits) for bits in _lanes(pop(), width)]
            items = []
            for a, b in zip(left, right):
                if stem in ("add", "sub", "mul", "div"):
                    items.append(encode(_fp_arith(stem, a, b)))
                elif stem == "min":
                    items.append(encode(a if a < b else b))
                elif stem == "max":
                    items.append(encode(a if a > b else b))
                elif stem == "pmin":
                    items.append(encode(b if b < a else a))
                elif stem == "pmax":
                    items.append(encode(b if a < b else a))
                else:
                    holds = {"eq": a == b, "ne": a != b, "lt": a < b, "gt": a > b,
                             "le": a <= b, "ge": a >= b}[stem]
                    items.append(((1 << width) - 1) if holds else 0)
            push(_pack(items, width))
            return True
        if stem.startswith("convert"):
            src = _lanes(pop(), 32)
            chosen = src[:lanes]
            signed = stem.endswith("_s")
            items = [encode(float(_signed_lane(lane, 32) if signed else lane)) for lane in chosen]
            push(_pack(items, width))
            return True
        if stem == "demote_f64x2_zero":
            src = [_f64_from_bits(bits) for bits in _lanes(pop(), 64)]
            items = [_f32_to_bits(src[0]), _f32_to_bits(src[1]), 0, 0]
            push(_pack(items, 32))
            return True
        if stem == "promote_low_f32x4":
            src = [_f32_from_bits(bits) for bits in _lanes(pop(), 32)]
            push(_pack([_f64_to_bits(src[0]), _f64_to_bits(src[1])], 64))
            return True
    if op == "v128.bitselect":
        mask, right, left = pop(), pop(), pop()
        push(((left & mask) | (right & ~mask)) & ((1 << 128) - 1))
        return True
    if op == "i8x16.shuffle":
        right, left = pop(), pop()
        source = _lanes(left, 8) + _lanes(right, 8)
        indices = [int(part, 0) for part in operand.split()]
        push(_pack([source[index] for index in indices], 8))
        return True
    if op in ("i8x16.swizzle",):
        indexes, data = pop(), pop()
        lanes, choose = _lanes(data, 8), _lanes(indexes, 8)
        push(_pack([lanes[index] if index < 16 else 0 for index in choose], 8))
        return True
    if "." in op:
        kind, stem = op.split(".", 1)
        if kind in ("i8x16", "i16x8", "i32x4", "i64x2"):
            width = _simd_width(kind)
            mask = (1 << width) - 1
            if stem in ("extract_lane", "extract_lane_s", "extract_lane_u"):
                lane = int(operand, 0)
                value = _lanes(pop(), width)[lane]
                if stem == "extract_lane_s":
                    value = _signed_lane(value, width) & 0xFFFFFFFF
                push(value)
                return True
            if stem == "replace_lane":
                lane = int(operand, 0)
                value, vector = pop(), pop()
                lanes = _lanes(vector, width)
                lanes[lane] = value & mask
                push(_pack(lanes, width))
                return True
            if stem in ("abs", "neg", "popcnt", "all_true", "bitmask"):
                lanes = _lanes(pop(), width)
                if stem == "abs":
                    push(_pack([abs(_signed_lane(lane, width)) & mask for lane in lanes], width))
                elif stem == "neg":
                    push(_pack([(-lane) & mask for lane in lanes], width))
                elif stem == "popcnt":
                    push(_pack([lane.bit_count() for lane in lanes], width))
                elif stem == "all_true":
                    push(int(all(lanes)))
                else:
                    bits = 0
                    for index, lane in enumerate(lanes):
                        if lane & (1 << (width - 1)):
                            bits |= 1 << index
                    push(bits)
                return True
            if stem in ("mul", "eq", "ne", "lt_s", "lt_u", "gt_s", "gt_u",
                        "le_s", "le_u", "ge_s", "ge_u", "min_s", "min_u",
                        "max_s", "max_u", "shl", "shr_s", "shr_u",
                        "add_sat_s", "add_sat_u", "sub_sat_s", "sub_sat_u",
                        "avgr_u"):
                if stem in ("shl", "shr_s", "shr_u"):
                    amount = pop() & (width - 1)
                    lanes = _lanes(pop(), width)
                    out = []
                    for lane in lanes:
                        if stem == "shl":
                            out.append((lane << amount) & mask)
                        elif stem == "shr_u":
                            out.append(lane >> amount)
                        else:
                            out.append(_signed_lane(lane, width) >> amount & mask)
                    push(_pack(out, width))
                    return True
                right, left = _lanes(pop(), width), _lanes(pop(), width)
                out = []
                for a, b in zip(left, right):
                    sa, sb = _signed_lane(a, width), _signed_lane(b, width)
                    if stem == "mul":
                        out.append((a * b) & mask)
                    elif stem == "eq":
                        out.append(mask if a == b else 0)
                    elif stem == "ne":
                        out.append(mask if a != b else 0)
                    elif stem == "lt_s":
                        out.append(mask if sa < sb else 0)
                    elif stem == "lt_u":
                        out.append(mask if a < b else 0)
                    elif stem == "gt_s":
                        out.append(mask if sa > sb else 0)
                    elif stem == "gt_u":
                        out.append(mask if a > b else 0)
                    elif stem == "le_s":
                        out.append(mask if sa <= sb else 0)
                    elif stem == "le_u":
                        out.append(mask if a <= b else 0)
                    elif stem == "ge_s":
                        out.append(mask if sa >= sb else 0)
                    elif stem == "ge_u":
                        out.append(mask if a >= b else 0)
                    elif stem == "min_s":
                        out.append(a if sa < sb else b)
                    elif stem == "min_u":
                        out.append(a if a < b else b)
                    elif stem == "max_s":
                        out.append(a if sa > sb else b)
                    elif stem == "max_u":
                        out.append(a if a > b else b)
                    elif stem == "add_sat_s":
                        out.append(_sat_s(sa + sb, width))
                    elif stem == "add_sat_u":
                        out.append(_sat_u(a + b, width))
                    elif stem == "sub_sat_s":
                        out.append(_sat_s(sa - sb, width))
                    elif stem == "sub_sat_u":
                        out.append(_sat_u(a - b, width))
                    else:
                        out.append((a + b + 1) // 2)
                push(_pack(out, width))
                return True
            if stem.startswith("extend_"):
                source_width = 8 if "i8x16" in stem else 16 if "i16x8" in stem else 32
                lanes = _lanes(pop(), source_width)
                half = len(lanes) // 2
                chosen = lanes[:half] if "_low_" in stem else lanes[half:]
                if stem.endswith("_s"):
                    chosen = [_signed_lane(lane, source_width) & mask for lane in chosen]
                push(_pack(chosen, width))
                return True
            if stem.startswith("extmul_"):
                source_width = 8 if "i8x16" in stem else 16 if "i16x8" in stem else 32
                right, left = _lanes(pop(), source_width), _lanes(pop(), source_width)
                half = len(left) // 2
                left = left[:half] if "_low_" in stem else left[half:]
                right = right[:half] if "_low_" in stem else right[half:]
                signed = stem.endswith("_s")
                out = []
                for a, b in zip(left, right):
                    if signed:
                        out.append((_signed_lane(a, source_width) *
                                    _signed_lane(b, source_width)) & mask)
                    else:
                        out.append((a * b) & mask)
                push(_pack(out, width))
                return True
            if stem.startswith("extadd_pairwise_"):
                source_width = width // 2
                lanes = _lanes(pop(), source_width)
                signed = stem.endswith("_s")
                out = []
                for index in range(0, len(lanes), 2):
                    a, b = lanes[index], lanes[index + 1]
                    if signed:
                        out.append((_signed_lane(a, source_width) +
                                    _signed_lane(b, source_width)) & mask)
                    else:
                        out.append((a + b) & mask)
                push(_pack(out, width))
                return True
            if stem.startswith("narrow_"):
                right, left = pop(), pop()
                source_width = width * 2
                lanes = _lanes(left, source_width) + _lanes(right, source_width)
                signed = stem.endswith("_s")
                out = []
                for lane in lanes:
                    value = _signed_lane(lane, source_width)
                    out.append(_sat_s(value, width) if signed else _sat_u(value, width))
                push(_pack(out, width))
                return True
    if op in ("ref.null", "ref.is_null", "ref.eq"):
        if op == "ref.null":
            push(0)
        elif op == "ref.is_null":
            push(int(pop() == 0))
        else:
            right, left = pop(), pop()
            push(int(left == right))
        return True
    return False


class WasmRunner(BytecodeRunner):
    family = "wasm"

    def run(self, example):
        state = self.execute(example)
        result = []
        for spec in example["report"]:
            name = spec.split(":")[0]
            if name not in state:
                raise ValueError(f"{name} is not in the recorded state")
            result.append([name, f"0x{state[name] & ((1 << 128) - 1):x}"])
        return result

    def execute(self, example):
        stack, locals_, memory = [], {f"local{i}": 0 for i in range(8)}, bytearray()
        globals_ = {f"global{i}": 0 for i in range(4)}

        def mem_write(address, data):
            if len(memory) < address + len(data):
                memory.extend(b"\x00" * (address + len(data) - len(memory)))
            memory[address:address + len(data)] = data

        def mem_read(address, size):
            data = bytes(memory[address:address + size])
            return data + b"\x00" * (size - len(data))

        for name, value in example.get("before", []):
            if name.startswith("stack["):
                index = int(name[6:-1])
                while len(stack) <= index:
                    stack.append(0)
                stack[index] = int(value, 0)
            elif name in locals_ or name.startswith("local"):
                locals_[name] = int(value, 0)
            elif name in globals_ or name.startswith("global"):
                globals_[name] = int(value, 0)
            elif name.startswith("["):
                address = int(name[1:name.index("]")], 0)
                raw = int(value, 0)
                width = max(1, (len(value) - 2) // 2)
                mem_write(address, raw.to_bytes(width, "little"))
            else:
                raise ValueError(f"unknown WASM state {name!r}")
        stack = list(reversed(stack)) if stack else []

        def pop():
            if not stack:
                raise ValueError("WASM stack underflow")
            return stack.pop()

        def rotl(value, amount, width):
            amount &= width - 1
            mask = (1 << width) - 1
            value &= mask
            return ((value << amount) | (value >> (width - amount))) & mask if amount else value

        def rotr(value, amount, width):
            return rotl(value, width - (amount & (width - 1)), width)

        program = []
        for text in _split(example["asm"]):
            op, _, operand = text.partition(" ")
            program.append((op.lower(), operand.strip()))
        ends = {}
        stack_idx = []
        for index, (op, _operand) in enumerate(program):
            if op in ("block", "loop", "if"):
                stack_idx.append(index)
            elif op == "end" and stack_idx:
                start = stack_idx.pop()
                ends[start] = index
        controls = []
        pc, steps = 0, 0
        while pc < len(program):
            steps += 1
            if steps > 4096:
                raise ValueError("WASM step limit exceeded")
            op, operand = program[pc]
            next_pc = pc + 1
            if op == "nop":
                pass
            elif op == "end":
                if controls:
                    controls.pop()
            elif op in ("block", "loop"):
                controls.append((op, pc, ends.get(pc, len(program) - 1)))
            elif op == "if":
                taken = bool(pop())
                controls.append(("if", pc, ends.get(pc, len(program) - 1)))
                if not taken:
                    # Skip to else or end.
                    depth = 1
                    scan = pc + 1
                    while scan < len(program) and depth:
                        token = program[scan][0]
                        if token in ("block", "loop", "if"):
                            depth += 1
                        elif token == "end":
                            depth -= 1
                        elif token == "else" and depth == 1:
                            break
                        scan += 1
                    if scan < len(program) and program[scan][0] == "else":
                        next_pc = scan + 1
                    else:
                        next_pc = scan
            elif op == "else":
                if controls:
                    next_pc = controls[-1][2]
            elif op in ("br", "br_if"):
                depth = int(operand or "0", 0)
                take = True if op == "br" else bool(pop())
                if take:
                    if depth >= len(controls):
                        break
                    del controls[len(controls) - depth:]
                    kind, start, end = controls[-1]
                    next_pc = start + 1 if kind == "loop" else end
            elif op == "i32.const":
                stack.append(_u32(int(operand, 0)))
            elif op == "i64.const":
                stack.append(_u64(int(operand, 0)))
            elif op in ("i32.add", "i64.add"):
                width = 32 if op.startswith("i32") else 64
                stack.append((pop() + pop()) & ((1 << width) - 1))
            elif op in ("i32.sub", "i64.sub"):
                b, a = pop(), pop()
                width = 32 if op.startswith("i32") else 64
                stack.append((a - b) & ((1 << width) - 1))
            elif op in ("i32.mul", "i64.mul"):
                width = 32 if op.startswith("i32") else 64
                stack.append((pop() * pop()) & ((1 << width) - 1))
            elif op in ("i32.and", "i64.and"):
                stack.append(pop() & pop())
            elif op in ("i32.or", "i64.or"):
                stack.append(pop() | pop())
            elif op in ("i32.xor", "i64.xor"):
                stack.append(pop() ^ pop())
            elif op in ("i32.div_s", "i64.div_s"):
                b, a = pop(), pop()
                signed = _i32 if op.startswith("i32") else _i64
                if signed(b) == 0:
                    raise ValueError(f"{op} by zero")
                stack.append(_trunc_div(signed(a), signed(b)) & ((1 << (32 if op.startswith("i32") else 64)) - 1))
            elif op in ("i32.div_u", "i64.div_u"):
                b, a = pop(), pop()
                if b == 0:
                    raise ValueError(f"{op} by zero")
                stack.append(a // b)
            elif op in ("i32.rem_s", "i64.rem_s"):
                b, a = pop(), pop()
                signed = _i32 if op.startswith("i32") else _i64
                if signed(b) == 0:
                    raise ValueError(f"{op} by zero")
                sa, sb = signed(a), signed(b)
                stack.append((sa - _trunc_div(sa, sb) * sb) & ((1 << (32 if op.startswith("i32") else 64)) - 1))
            elif op in ("i32.rem_u", "i64.rem_u"):
                b, a = pop(), pop()
                if b == 0:
                    raise ValueError(f"{op} by zero")
                stack.append(a % b)
            elif op in ("i32.shl", "i64.shl"):
                b, a = pop(), pop()
                width = 32 if op.startswith("i32") else 64
                stack.append((a << (b & (width - 1))) & ((1 << width) - 1))
            elif op in ("i32.shr_u", "i64.shr_u"):
                b, a = pop(), pop()
                width = 32 if op.startswith("i32") else 64
                stack.append((a & ((1 << width) - 1)) >> (b & (width - 1)))
            elif op in ("i32.shr_s", "i64.shr_s"):
                b, a = pop(), pop()
                signed = _i32 if op.startswith("i32") else _i64
                width = 32 if op.startswith("i32") else 64
                stack.append(signed(a) >> (b & (width - 1)) & ((1 << width) - 1))
            elif op in ("i32.rotl", "i64.rotl"):
                b, a = pop(), pop()
                stack.append(rotl(a, b, 32 if op.startswith("i32") else 64))
            elif op in ("i32.rotr", "i64.rotr"):
                b, a = pop(), pop()
                stack.append(rotr(a, b, 32 if op.startswith("i32") else 64))
            elif op in ("i32.clz", "i64.clz"):
                width = 32 if op.startswith("i32") else 64
                value = pop() & ((1 << width) - 1)
                stack.append(width if value == 0 else width - value.bit_length())
            elif op in ("i32.ctz", "i64.ctz"):
                width = 32 if op.startswith("i32") else 64
                value = pop() & ((1 << width) - 1)
                stack.append(width if value == 0 else (value & -value).bit_length() - 1)
            elif op in ("i32.popcnt", "i64.popcnt"):
                width = 32 if op.startswith("i32") else 64
                stack.append((pop() & ((1 << width) - 1)).bit_count())
            elif op in ("i32.eqz", "i64.eqz"):
                stack.append(int(pop() == 0))
            elif op in ("i32.eq", "i64.eq", "i32.ne", "i64.ne",
                        "i32.lt_s", "i64.lt_s", "i32.lt_u", "i64.lt_u",
                        "i32.gt_s", "i64.gt_s", "i32.gt_u", "i64.gt_u",
                        "i32.le_s", "i64.le_s", "i32.le_u", "i64.le_u",
                        "i32.ge_s", "i64.ge_s", "i32.ge_u", "i64.ge_u"):
                b, a = pop(), pop()
                signed = _i32 if op.startswith("i32") else _i64
                kind = op.split(".", 1)[1]
                left_s, right_s = signed(a), signed(b)
                holds = {
                    "eq": a == b, "ne": a != b,
                    "lt_s": left_s < right_s, "gt_s": left_s > right_s,
                    "le_s": left_s <= right_s, "ge_s": left_s >= right_s,
                    "lt_u": a < b, "gt_u": a > b, "le_u": a <= b, "ge_u": a >= b,
                }[kind]
                stack.append(int(holds))
            elif op == "i32.wrap_i64":
                stack.append(_u32(pop()))
            elif op == "i64.extend_i32_s":
                stack.append(_u64(_i32(pop())))
            elif op == "i64.extend_i32_u":
                stack.append(_u32(pop()))
            elif op == "i32.extend8_s":
                value = pop() & 0xFF
                stack.append(_u32(value - 0x100 if value & 0x80 else value))
            elif op == "i32.extend16_s":
                value = pop() & 0xFFFF
                stack.append(_u32(value - 0x10000 if value & 0x8000 else value))
            elif op == "i64.extend8_s":
                value = pop() & 0xFF
                stack.append(_u64(value - 0x100 if value & 0x80 else value))
            elif op == "i64.extend16_s":
                value = pop() & 0xFFFF
                stack.append(_u64(value - 0x10000 if value & 0x8000 else value))
            elif op == "i64.extend32_s":
                stack.append(_u64(_i32(pop())))
            elif op == "select":
                cond, second, first = pop(), pop(), pop()
                stack.append(first if cond else second)
            elif op == "drop":
                pop()
            elif op == "local.get":
                stack.append(locals_[f"local{int(operand, 0)}"])
            elif op == "local.set":
                locals_[f"local{int(operand, 0)}"] = pop()
            elif op == "local.tee":
                locals_[f"local{int(operand, 0)}"] = stack[-1]
            elif op == "return":
                break
            elif op == "unreachable":
                raise ValueError("unreachable")
            elif op in ("i32.load", "i32.load8_s", "i32.load8_u", "i32.load16_s",
                        "i32.load16_u", "i64.load", "i64.load8_s", "i64.load8_u",
                        "i64.load16_s", "i64.load16_u", "i64.load32_s",
                        "i64.load32_u"):
                address = pop()
                width = {"i32.load": 4, "i64.load": 8, "i32.load8_s": 1,
                         "i32.load8_u": 1, "i64.load8_s": 1, "i64.load8_u": 1,
                         "i32.load16_s": 2, "i32.load16_u": 2, "i64.load16_s": 2,
                         "i64.load16_u": 2, "i64.load32_s": 4, "i64.load32_u": 4}[op]
                raw = int.from_bytes(mem_read(address, width), "little")
                if op.endswith("_s"):
                    bits = 8 * width
                    if raw & (1 << (bits - 1)):
                        raw -= 1 << bits
                    raw &= (1 << (64 if op.startswith("i64") else 32)) - 1
                stack.append(raw)
            elif op in ("i32.store", "i32.store8", "i32.store16",
                        "i64.store", "i64.store8", "i64.store16", "i64.store32"):
                value, address = pop(), pop()
                width = {"i32.store": 4, "i64.store": 8, "i32.store8": 1,
                         "i64.store8": 1, "i32.store16": 2, "i64.store16": 2,
                         "i64.store32": 4}[op]
                mem_write(address, (value & ((1 << (8 * width)) - 1)).to_bytes(width, "little"))
            elif op == "memory.size":
                stack.append((len(memory) + 65535) // 65536)
            elif op == "memory.grow":
                delta = pop()
                old = (len(memory) + 65535) // 65536
                memory.extend(b"\x00" * (delta * 65536))
                stack.append(old)
            elif op == "memory.fill":
                size, value, dest = pop(), pop(), pop()
                mem_write(dest, bytes([value & 0xFF]) * size)
            elif op == "memory.copy":
                size, source, dest = pop(), pop(), pop()
                mem_write(dest, mem_read(source, size))
            elif op == "v128.const":
                shape, *items = operand.split()
                width = {"i8x16": 8, "i16x8": 16, "i32x4": 32, "i64x2": 64}[shape]
                if len(items) != 128 // width:
                    raise ValueError(f"v128.const {shape} needs {128 // width} lanes")
                stack.append(_pack([int(item, 0) for item in items], width))
            elif op in ("v128.and", "v128.or", "v128.xor", "v128.andnot"):
                b, a = pop(), pop()
                stack.append({"v128.and": a & b, "v128.or": a | b, "v128.xor": a ^ b,
                              "v128.andnot": a & ~b}[op] & ((1 << 128) - 1))
            elif op == "v128.not":
                stack.append((~pop()) & ((1 << 128) - 1))
            elif op == "v128.any_true":
                stack.append(int(pop() != 0))
            elif op.endswith(".splat") and op.split(".", 1)[0] in (
                    "i8x16", "i16x8", "i32x4", "i64x2"):
                kind = op.split(".", 1)[0]
                width = {"i8x16": 8, "i16x8": 16, "i32x4": 32, "i64x2": 64}[kind]
                lanes = 128 // width
                value = pop() & ((1 << width) - 1)
                packed = 0
                for lane in range(lanes):
                    packed |= value << (lane * width)
                stack.append(packed)
            elif op in ("i8x16.add", "i16x8.add", "i32x4.add", "i64x2.add",
                        "i8x16.sub", "i16x8.sub", "i32x4.sub", "i64x2.sub"):
                kind, stem = op.split(".", 1)
                width = {"i8x16": 8, "i16x8": 16, "i32x4": 32, "i64x2": 64}[kind]
                lanes = 128 // width
                mask = (1 << width) - 1
                b, a = pop(), pop()
                packed = 0
                for lane in range(lanes):
                    left = (a >> (lane * width)) & mask
                    right = (b >> (lane * width)) & mask
                    value = (left + right) if stem == "add" else (left - right)
                    packed |= (value & mask) << (lane * width)
                stack.append(packed)
            elif op == "br_table":
                labels_for = operand.split()
                index = pop()
                depth = int(labels_for[index] if 0 <= index < len(labels_for) - 1
                            else labels_for[-1], 0)
                if depth >= len(controls):
                    break
                del controls[len(controls) - depth:]
                kind, start, end = controls[-1]
                next_pc = start + 1 if kind == "loop" else end
            elif op == "global.get":
                stack.append(globals_[f"global{int(operand or '0', 0)}"])
            elif op == "global.set":
                globals_[f"global{int(operand or '0', 0)}"] = pop()
            elif _apply_wasm_extra(op, operand, stack, pop, mem_read, mem_write):
                pass
            else:
                raise ValueError(f"the WASM evaluator does not implement {op!r}")
            pc = next_pc
        top_first = list(reversed(stack))
        state = {f"stack[{i}]": value for i, value in enumerate(top_first)}
        state.update(locals_)
        state.update(globals_)
        for address in range(0, len(memory), 4):
            state[f"[0x{address:x}]"] = int.from_bytes(mem_read(address, 4), "little")
        return state


class CilRunner(BytecodeRunner):
    family = "cil"

    def execute(self, example):
        stack, locals_, args, heap = [], [0] * 8, [0] * 8, []
        for name, value in example.get("before", []):
            if name.startswith("stack["):
                index = int(name[6:-1])
                while len(stack) <= index:
                    stack.append(0)
                stack[index] = int(value, 0)
            elif name.startswith("local["):
                locals_[int(name[6:-1])] = int(value, 0)
            elif name.startswith("arg["):
                args[int(name[4:-1])] = int(value, 0)
            else:
                raise ValueError(f"unknown CIL state {name!r}")
        stack = list(reversed(stack)) if stack else []

        def pop():
            if not stack:
                raise ValueError("CIL stack underflow")
            return stack.pop()

        def slot(address):
            """The storage a managed pointer names: locals at 0x1000, arguments at 0x2000."""
            if 0x1000 <= address < 0x1040:
                return locals_, (address - 0x1000) // 8
            if 0x2000 <= address < 0x2040:
                return args, (address - 0x2000) // 8
            raise ValueError(f"CIL address {address:#x} names no local or argument")

        program, labels = _program(example["asm"])
        pc, steps = 0, 0
        while pc < len(program):
            steps += 1
            if steps > 4096:
                raise ValueError("CIL step limit exceeded")
            op, operand = program[pc]
            next_pc = pc + 1
            if op == "nop":
                pass
            elif op == "ldc.i4.m1":
                stack.append(-1)
            elif op.startswith("ldc.i4.") and op[-1].isdigit():
                stack.append(int(op.rsplit(".", 1)[1]))
            elif op in ("ldc.i4", "ldc.i4.s", "ldc.i8"):
                stack.append(int(operand, 0))
            elif op == "add":
                stack.append(pop() + pop())
            elif op == "sub":
                b, a = pop(), pop()
                stack.append(a - b)
            elif op == "mul":
                stack.append(pop() * pop())
            elif op in ("div", "div.un"):
                b, a = pop(), pop()
                if b == 0:
                    raise ValueError(f"{op} by zero")
                stack.append(_trunc_div(a, b) if op == "div" else (a & 0xFFFFFFFF) // (b & 0xFFFFFFFF))
            elif op in ("rem", "rem.un"):
                b, a = pop(), pop()
                if b == 0:
                    raise ValueError(f"{op} by zero")
                if op == "rem":
                    stack.append(a - _trunc_div(a, b) * b)
                else:
                    stack.append((a & 0xFFFFFFFF) % (b & 0xFFFFFFFF))
            elif op == "neg":
                stack.append(-pop())
            elif op == "not":
                stack.append(~pop())
            elif op == "and":
                stack.append(pop() & pop())
            elif op == "or":
                stack.append(pop() | pop())
            elif op == "xor":
                stack.append(pop() ^ pop())
            elif op == "shl":
                b, a = pop(), pop()
                stack.append(a << b)
            elif op == "shr":
                b, a = pop(), pop()
                stack.append(a >> b)
            elif op == "shr.un":
                b, a = pop(), pop()
                stack.append((a & 0xFFFFFFFF) >> b)
            elif op in ("ceq", "cgt", "cgt.un", "clt", "clt.un"):
                b, a = pop(), pop()
                holds = {"ceq": a == b, "cgt": a > b, "clt": a < b,
                         "cgt.un": (a & 0xFFFFFFFF) > (b & 0xFFFFFFFF),
                         "clt.un": (a & 0xFFFFFFFF) < (b & 0xFFFFFFFF)}[op]
                stack.append(int(holds))
            elif op in ("conv.i1", "conv.u1", "conv.i2", "conv.u2", "conv.i4",
                        "conv.u4", "conv.i8", "conv.u8", "conv.i", "conv.u"):
                value = pop()
                if op in ("conv.i1",):
                    value &= 0xFF
                    value = value - 0x100 if value & 0x80 else value
                elif op == "conv.u1":
                    value &= 0xFF
                elif op == "conv.i2":
                    value &= 0xFFFF
                    value = value - 0x10000 if value & 0x8000 else value
                elif op == "conv.u2":
                    value &= 0xFFFF
                elif op in ("conv.i4", "conv.i"):
                    value = _i32(value)
                elif op in ("conv.u4", "conv.u"):
                    value = _u32(value)
                elif op == "conv.u8" and value < 0:
                    value = _u32(value)
                stack.append(value)
            elif op == "dup":
                stack.append(stack[-1])
            elif op == "pop":
                pop()
            elif re.fullmatch(r"ldloc\.[0-3]", op):
                stack.append(locals_[int(op[-1])])
            elif re.fullmatch(r"stloc\.[0-3]", op):
                locals_[int(op[-1])] = pop()
            elif op in ("ldloc", "ldloc.s"):
                stack.append(locals_[int(operand, 0)])
            elif op in ("stloc", "stloc.s"):
                locals_[int(operand, 0)] = pop()
            elif re.fullmatch(r"ldarg\.[0-3]", op):
                stack.append(args[int(op[-1])])
            elif op in ("ldarg", "ldarg.s"):
                stack.append(args[int(operand, 0)])
            elif op in ("starg", "starg.s"):
                args[int(operand, 0)] = pop()
            elif op in ("br", "br.s"):
                next_pc = _target(operand, labels, pc)
            elif op in ("brtrue", "brtrue.s"):
                if pop():
                    next_pc = _target(operand, labels, pc)
            elif op in ("brfalse", "brfalse.s"):
                if not pop():
                    next_pc = _target(operand, labels, pc)
            elif re.fullmatch(r"b(eq|ge|gt|le|lt|ne)(\.un)?(\.s)?", op):
                right, left = pop(), pop()
                kind = op[:-2] if op.endswith(".s") else op
                unsigned = kind.endswith(".un")
                stem = kind[:-3] if unsigned else kind
                if unsigned:
                    left, right = left & 0xFFFFFFFF, right & 0xFFFFFFFF
                holds = {"beq": left == right, "bne": left != right,
                         "bge": left >= right, "bgt": left > right,
                         "ble": left <= right, "blt": left < right}[stem]
                if holds:
                    next_pc = _target(operand, labels, pc)
            elif op == "ret":
                break
            elif op == "ldnull":
                stack.append(0)
            elif op in ("leave", "leave.s"):
                stack.clear()
                next_pc = _target(operand, labels, pc)
            elif op == "switch":
                targets = [part.strip() for part in operand.split(",") if part.strip()]
                index = pop()
                if 0 <= index < len(targets):
                    next_pc = _target(targets[index], labels, pc)
            elif op.startswith("add.ovf") or op.startswith("sub.ovf") or op.startswith("mul.ovf"):
                b, a = pop(), pop()
                unsigned = op.endswith(".un")
                if op.startswith("add"):
                    value = (a & 0xFFFFFFFF) + (b & 0xFFFFFFFF) if unsigned else a + b
                elif op.startswith("sub"):
                    value = (a & 0xFFFFFFFF) - (b & 0xFFFFFFFF) if unsigned else a - b
                else:
                    value = (a & 0xFFFFFFFF) * (b & 0xFFFFFFFF) if unsigned else a * b
                if unsigned:
                    if not 0 <= value <= 0xFFFFFFFF:
                        raise ValueError(f"{op} overflow")
                elif not -0x80000000 <= value <= 0x7FFFFFFF:
                    raise ValueError(f"{op} overflow")
                stack.append(value)
            elif op.startswith("conv.ovf."):
                value = pop()
                limits = {
                    "i1": (-128, 127), "u1": (0, 255), "i2": (-32768, 32767),
                    "u2": (0, 65535), "i4": (-0x80000000, 0x7FFFFFFF),
                    "u4": (0, 0xFFFFFFFF), "i8": (-0x8000000000000000, 0x7FFFFFFFFFFFFFFF),
                    "u8": (0, 0xFFFFFFFFFFFFFFFF), "i": (-0x80000000, 0x7FFFFFFF),
                    "u": (0, 0xFFFFFFFF),
                }
                stem = op.split(".")[-1]
                unsigned_src = stem == "un"
                if unsigned_src:
                    stem = op.split(".")[-2]
                    value = value & 0xFFFFFFFF
                low, high = limits[stem]
                if not low <= value <= high:
                    raise ValueError(f"{op} overflow")
                stack.append(value)
            elif op in ("ldc.r4", "ldc.r8"):
                stack.append(_f32_to_bits(_parse_float(operand)) if op == "ldc.r4"
                             else _f64_to_bits(_parse_float(operand)))
            elif op in ("conv.r4", "conv.r8", "conv.r.un"):
                value = pop()
                if op == "conv.r.un":
                    value = value & 0xFFFFFFFF
                stack.append(_f32_to_bits(float(value)) if op == "conv.r4"
                             else _f64_to_bits(float(value)))
            elif op == "ckfinite":
                bits = stack[-1]
                value = _f64_from_bits(bits)
                if math.isnan(value) or math.isinf(value):
                    raise ValueError("ckfinite of a non-finite value")
            elif op in ("volatile.", "unaligned."):
                pass
            elif op == "newarr":
                count = pop()
                if count < 0:
                    raise ValueError("newarr of a negative length")
                heap.append([0] * count)
                stack.append(len(heap))
            elif op == "ldlen":
                ref = pop()
                if ref <= 0 or ref > len(heap):
                    raise ValueError("ldlen of a missing array")
                stack.append(len(heap[ref - 1]))
            elif op.startswith("ldelem"):
                index, ref = pop(), pop()
                if ref <= 0 or ref > len(heap):
                    raise ValueError(f"{op} of a missing array")
                stack.append(heap[ref - 1][index])
            elif op.startswith("stelem"):
                value, index, ref = pop(), pop(), pop()
                if ref <= 0 or ref > len(heap):
                    raise ValueError(f"{op} of a missing array")
                heap[ref - 1][index] = value
            elif op in ("ldloca", "ldloca.s"):
                stack.append(0x1000 + 8 * int(operand, 0))
            elif op in ("ldarga", "ldarga.s"):
                stack.append(0x2000 + 8 * int(operand, 0))
            elif op.startswith("ldind."):
                address = pop()
                value = slot(address)[0][slot(address)[1]]
                kind = op.split(".")[1]
                if kind in ("i1", "u1", "i2", "u2"):
                    value = _narrow(value, 8 if kind[1] == "1" else 16, kind[0] == "i")
                stack.append(value)
            elif op.startswith("stind."):
                value, address = pop(), pop()
                kind = op.split(".")[1]
                if kind in ("i1", "i2"):
                    value = _narrow(value, 8 if kind == "i1" else 16, True)
                store, index = slot(address)
                store[index] = value
            else:
                raise ValueError(f"the CIL evaluator does not implement {op!r}")
            pc = next_pc
        top_first = list(reversed(stack))
        state = {f"stack[{i}]": value for i, value in enumerate(top_first)}
        state.update({f"local[{i}]": value for i, value in enumerate(locals_)})
        state.update({f"arg[{i}]": value for i, value in enumerate(args)})
        return state


RUNNERS = {
    "jvm": JvmRunner(),
    "dex": DexRunner(),
    "python": PythonRunner(),
    "lua": LuaRunner(),
    "luajit": LuaJitRunner(),
    "luau": LuauRunner(),
    "luastack": LuaStackRunner(),
    "wasm": WasmRunner(),
    "cil": CilRunner(),
}
