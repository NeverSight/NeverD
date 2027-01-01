"""Opcode inventories and reference evaluators for the bytecode families.

The instruction reference documents JVM, DEX, CPython, Lua, LuaJIT, Luau,
classic Lua, WebAssembly and CIL the way it documents EVM and SBF: one entry
per mnemonic, and examples a small evaluator can run. The inventories below
are the names `check --complete` requires. The evaluators implement the
integer subset the worked examples use.
"""
from __future__ import annotations

import re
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


def _split(asm):
    return [part.strip() for part in re.split(r"[;\n]", asm) if part.strip()]


def _state_map(pairs):
    return {name: int(value, 0) for name, value in pairs}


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
        stack, locals_ = [], [0] * 16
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
            stack.append(_u32(value) if -0x80000000 <= _i32(value) or True else value)

        def pop():
            if not stack:
                raise ValueError("JVM stack underflow")
            return stack.pop()

        for text in _split(example["asm"]):
            op, _, operand = text.partition(" ")
            op = op.lower()
            if op == "nop":
                continue
            if op.startswith("iconst_"):
                push(-1 if op.endswith("m1") else int(op.split("_")[1]))
            elif op in ("bipush", "sipush"):
                push(int(operand, 0))
            elif op == "iload":
                push(locals_[int(operand, 0)])
            elif re.fullmatch(r"iload_[0-3]", op):
                push(locals_[int(op[-1])])
            elif op == "istore":
                locals_[int(operand, 0)] = pop()
            elif re.fullmatch(r"istore_[0-3]", op):
                locals_[int(op[-1])] = pop()
            elif op == "iadd":
                push(_i32(pop() + pop()))
            elif op == "isub":
                b, a = pop(), pop()
                push(_i32(a - b))
            elif op == "imul":
                push(_i32(pop() * pop()))
            elif op == "idiv":
                b, a = pop(), pop()
                if _i32(b) == 0:
                    raise ValueError("idiv by zero")
                push(_i32(int(_i32(a) / _i32(b))))
            elif op == "irem":
                b, a = pop(), pop()
                if _i32(b) == 0:
                    raise ValueError("irem by zero")
                sa, sb = _i32(a), _i32(b)
                push(_i32(sa - int(sa / sb) * sb))
            elif op == "ineg":
                push(_i32(-_i32(pop())))
            elif op == "iand":
                push(pop() & pop())
            elif op == "ior":
                push(pop() | pop())
            elif op == "ixor":
                push(pop() ^ pop())
            elif op == "ishl":
                b, a = pop(), pop()
                push(_u32(a << (b & 31)))
            elif op == "ishr":
                b, a = pop(), pop()
                push(_i32(_i32(a) >> (b & 31)))
            elif op == "iushr":
                b, a = pop(), pop()
                push(_u32(a) >> (b & 31))
            elif op == "pop":
                pop()
            elif op == "dup":
                stack.append(stack[-1])
            elif op == "swap":
                stack[-1], stack[-2] = stack[-2], stack[-1]
            elif op == "iinc":
                index, delta = operand.replace(",", " ").split()
                locals_[int(index, 0)] = _u32(locals_[int(index, 0)] + int(delta, 0))
            else:
                raise ValueError(f"the JVM evaluator does not implement {op!r}")
        top_first = list(reversed(stack))
        state = {f"stack[{i}]": value for i, value in enumerate(top_first)}
        state.update({f"local[{i}]": value for i, value in enumerate(locals_)})
        return state


class DexRunner(BytecodeRunner):
    family = "dex"

    def execute(self, example):
        regs = {f"v{i}": 0 for i in range(16)}
        for name, value in example.get("before", []):
            if name not in regs:
                raise ValueError(f"unknown DEX state {name!r}")
            regs[name] = int(value, 0)

        def parse_regs(operand):
            return [part.strip() for part in operand.split(",") if part.strip()]

        for text in _split(example["asm"]):
            op, _, operand = text.partition(" ")
            op = op.lower()
            args = parse_regs(operand)
            if op == "nop":
                continue
            if op in ("const/4", "const/16", "const"):
                regs[args[0]] = _u32(int(args[1], 0))
            elif op in ("move", "move/from16", "move/16"):
                regs[args[0]] = regs[args[1]]
            elif op == "neg-int":
                regs[args[0]] = _u32(-_i32(regs[args[1]]))
            elif op == "not-int":
                regs[args[0]] = _u32(~regs[args[1]])
            elif op.endswith("/2addr") or (op.endswith("-int") and len(args) == 2):
                dest, src = args[0], args[1]
                left, right = regs[dest], regs[src]
                regs[dest] = _u32(self._binop(op, left, right))
            elif op == "rsub-int":
                if len(args) != 3:
                    raise ValueError("rsub-int needs a destination, a register and a literal")
                regs[args[0]] = _u32(int(args[2], 0) - _i32(regs[args[1]]))
            elif op.endswith("-int") and len(args) == 3:
                regs[args[0]] = _u32(self._binop(op, regs[args[1]], regs[args[2]]))
            elif "/lit" in op:
                regs[args[0]] = _u32(self._binop(op, regs[args[1]], int(args[2], 0)))
            else:
                raise ValueError(f"the DEX evaluator does not implement {op!r}")
        return regs

    def _binop(self, op, left, right):
        kind = op.split("/")[0]
        if kind.startswith("rsub"):
            left, right = right, left
            kind = "sub-int"
        table = {
            "add-int": lambda: left + right,
            "sub-int": lambda: left - right,
            "mul-int": lambda: left * right,
            "div-int": lambda: int(_i32(left) / _i32(right)),
            "rem-int": lambda: _i32(left) - int(_i32(left) / _i32(right)) * _i32(right),
            "and-int": lambda: left & right,
            "or-int": lambda: left | right,
            "xor-int": lambda: left ^ right,
            "shl-int": lambda: left << (right & 31),
            "shr-int": lambda: _i32(left) >> (right & 31),
            "ushr-int": lambda: _u32(left) >> (right & 31),
        }
        if kind not in table:
            raise ValueError(f"the DEX evaluator does not implement {op!r}")
        if kind in ("div-int", "rem-int") and _i32(right) == 0:
            raise ValueError(f"{kind} by zero")
        return table[kind]()


class PythonRunner(BytecodeRunner):
    family = "python"

    def execute(self, example):
        stack = []
        for name, value in example.get("before", []):
            if name.startswith("stack["):
                index = int(name[6:-1])
                while len(stack) <= index:
                    stack.append(0)
                stack[index] = int(value, 0)
            else:
                raise ValueError(f"unknown Python state {name!r}")
        stack = list(reversed(stack)) if stack else []

        def pop():
            if not stack:
                raise ValueError("Python stack underflow")
            return stack.pop()

        for text in _split(example["asm"]):
            op, _, operand = text.partition(" ")
            op = op.lower()
            if op in ("nop", "cache", "resume"):
                continue
            if op in ("load_const", "load_small_int"):
                stack.append(int(operand, 0))
            elif op == "pop_top":
                pop()
            elif op in ("dup_top", "copy") and (not operand or operand == "1"):
                stack.append(stack[-1])
            elif op in ("binary_add", "binary_op") and (op == "binary_add" or operand in ("", "0", "+")):
                b, a = pop(), pop()
                stack.append(a + b)
            elif op == "binary_subtract":
                b, a = pop(), pop()
                stack.append(a - b)
            elif op == "binary_multiply":
                b, a = pop(), pop()
                stack.append(a * b)
            elif op == "unary_negative":
                stack.append(-pop())
            elif op == "unary_invert":
                stack.append(~pop())
            elif op == "unary_not":
                stack.append(int(pop() == 0))
            else:
                raise ValueError(f"the Python evaluator does not implement {op!r}")
        top_first = list(reversed(stack))
        return {f"stack[{i}]": value for i, value in enumerate(top_first)}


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
        for text in _split(example["asm"]):
            apply(text, regs, constants)
        regs.update(constants)
        return regs


class LuaRunner(RegisterRunner):
    family = "lua"

    def execute(self, example):
        def apply(text, regs, constants):
            op, _, operand = text.partition(" ")
            op = op.lower()
            args = [part.strip() for part in operand.split(",") if part.strip()]
            if op == "move":
                regs[args[0]] = regs[args[1]]
            elif op == "loadk":
                regs[args[0]] = constants[args[1]]
            elif op == "loadi":
                regs[args[0]] = int(args[1], 0)
            elif op in ("add", "sub", "mul"):
                a, b = regs[args[1]], regs[args[2]]
                regs[args[0]] = {"add": a + b, "sub": a - b, "mul": a * b}[op]
            elif op == "unm":
                regs[args[0]] = -regs[args[1]]
            else:
                raise ValueError(f"the Lua evaluator does not implement {op!r}")
        return self.execute_ops(example, apply)


class LuaJitRunner(RegisterRunner):
    family = "luajit"

    def execute(self, example):
        def apply(text, regs, constants):
            op, _, operand = text.partition(" ")
            op = op.lower()
            args = [part.strip() for part in operand.split(",") if part.strip()]
            if op == "mov":
                regs[args[0]] = regs[args[1]]
            elif op == "kshort":
                regs[args[0]] = int(args[1], 0)
            elif op in ("addvv", "subvv", "mulvv"):
                a, b = regs[args[1]], regs[args[2]]
                regs[args[0]] = {"addvv": a + b, "subvv": a - b, "mulvv": a * b}[op]
            elif op == "unm":
                regs[args[0]] = -regs[args[1]]
            else:
                raise ValueError(f"the LuaJIT evaluator does not implement {op!r}")
        return self.execute_ops(example, apply)


class LuauRunner(RegisterRunner):
    family = "luau"

    def execute(self, example):
        def apply(text, regs, constants):
            op, _, operand = text.partition(" ")
            op = op.lower()
            args = [part.strip() for part in operand.split(",") if part.strip()]
            if op == "move":
                regs[args[0]] = regs[args[1]]
            elif op == "loadn":
                regs[args[0]] = int(args[1], 0)
            elif op in ("add", "sub", "mul"):
                a, b = regs[args[1]], regs[args[2]]
                regs[args[0]] = {"add": a + b, "sub": a - b, "mul": a * b}[op]
            elif op == "minus":
                regs[args[0]] = -regs[args[1]]
            else:
                raise ValueError(f"the Luau evaluator does not implement {op!r}")
        return self.execute_ops(example, apply)


class LuaStackRunner(BytecodeRunner):
    family = "luastack"

    def execute(self, example):
        stack = []
        for name, value in example.get("before", []):
            if name.startswith("stack["):
                index = int(name[6:-1])
                while len(stack) <= index:
                    stack.append(0)
                stack[index] = int(value, 0)
            else:
                raise ValueError(f"unknown classic Lua state {name!r}")
        stack = list(reversed(stack)) if stack else []

        def pop():
            if not stack:
                raise ValueError("classic Lua stack underflow")
            return stack.pop()

        for text in _split(example["asm"]):
            op, _, operand = text.partition(" ")
            op = op.lower()
            if op in ("push0",):
                stack.append(0)
            elif op == "push1":
                stack.append(1)
            elif op == "push2":
                stack.append(2)
            elif op in ("pushbyte", "pushword", "pushint", "pushnum",
                        "pushnumber"):
                stack.append(int(operand, 0))
            elif op in ("addop", "add"):
                b, a = pop(), pop()
                stack.append(a + b)
            elif op in ("subop", "sub"):
                b, a = pop(), pop()
                stack.append(a - b)
            elif op in ("multop", "mult"):
                b, a = pop(), pop()
                stack.append(a * b)
            elif op == "pop":
                pop()
            else:
                raise ValueError(
                    f"the classic Lua evaluator does not implement {op!r}")
        top_first = list(reversed(stack))
        return {f"stack[{i}]": value for i, value in enumerate(top_first)}


class WasmRunner(BytecodeRunner):
    family = "wasm"

    def execute(self, example):
        stack, locals_ = [], {f"local{i}": 0 for i in range(8)}
        for name, value in example.get("before", []):
            if name.startswith("stack["):
                index = int(name[6:-1])
                while len(stack) <= index:
                    stack.append(0)
                stack[index] = int(value, 0)
            elif name in locals_ or name.startswith("local"):
                locals_[name] = int(value, 0)
            else:
                raise ValueError(f"unknown WASM state {name!r}")
        stack = list(reversed(stack)) if stack else []

        def pop():
            if not stack:
                raise ValueError("WASM stack underflow")
            return stack.pop()

        for text in _split(example["asm"]):
            op, _, operand = text.partition(" ")
            op = op.lower()
            if op == "nop":
                continue
            if op == "i32.const":
                stack.append(_u32(int(operand, 0)))
            elif op == "i32.add":
                stack.append(_u32(pop() + pop()))
            elif op == "i32.sub":
                b, a = pop(), pop()
                stack.append(_u32(a - b))
            elif op == "i32.mul":
                stack.append(_u32(pop() * pop()))
            elif op == "i32.and":
                stack.append(pop() & pop())
            elif op == "i32.or":
                stack.append(pop() | pop())
            elif op == "i32.xor":
                stack.append(pop() ^ pop())
            elif op == "drop":
                pop()
            elif op == "local.get":
                stack.append(locals_[f"local{int(operand, 0)}"])
            elif op == "local.set":
                locals_[f"local{int(operand, 0)}"] = pop()
            elif op == "local.tee":
                locals_[f"local{int(operand, 0)}"] = stack[-1]
            else:
                raise ValueError(f"the WASM evaluator does not implement {op!r}")
        top_first = list(reversed(stack))
        state = {f"stack[{i}]": value for i, value in enumerate(top_first)}
        state.update(locals_)
        return state


class CilRunner(BytecodeRunner):
    family = "cil"

    def execute(self, example):
        stack, locals_ = [], [0] * 8
        for name, value in example.get("before", []):
            if name.startswith("stack["):
                index = int(name[6:-1])
                while len(stack) <= index:
                    stack.append(0)
                stack[index] = int(value, 0)
            elif name.startswith("local["):
                locals_[int(name[6:-1])] = int(value, 0)
            else:
                raise ValueError(f"unknown CIL state {name!r}")
        stack = list(reversed(stack)) if stack else []

        def pop():
            if not stack:
                raise ValueError("CIL stack underflow")
            return stack.pop()

        for text in _split(example["asm"]):
            op, _, operand = text.partition(" ")
            op = op.lower()
            if op == "nop":
                continue
            if op == "ldc.i4.m1":
                stack.append(-1)
            elif op.startswith("ldc.i4.") and op[-1].isdigit():
                stack.append(int(op.rsplit(".", 1)[1]))
            elif op in ("ldc.i4", "ldc.i4.s"):
                stack.append(int(operand, 0))
            elif op == "add":
                stack.append(pop() + pop())
            elif op == "sub":
                b, a = pop(), pop()
                stack.append(a - b)
            elif op == "mul":
                stack.append(pop() * pop())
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
            elif op == "dup":
                stack.append(stack[-1])
            elif op == "pop":
                pop()
            elif re.fullmatch(r"ldloc\.[0-3]", op):
                stack.append(locals_[int(op[-1])])
            elif re.fullmatch(r"stloc\.[0-3]", op):
                locals_[int(op[-1])] = pop()
            else:
                raise ValueError(f"the CIL evaluator does not implement {op!r}")
        top_first = list(reversed(stack))
        state = {f"stack[{i}]": value for i, value in enumerate(top_first)}
        state.update({f"local[{i}]": value for i, value in enumerate(locals_)})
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
