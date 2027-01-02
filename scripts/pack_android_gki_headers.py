"""Pack scalar declarations for one Android 12 arm64 GKI build.

Use explicit source declarations, the configured release and optional
Module.symvers CRCs. Each signature needs corroborating image evidence
from the loader. No kernel binary or debug information is a build input.
"""

import argparse
import gzip
import hashlib
from collections import Counter
from pathlib import Path
import re


# Restricted Itanium encodings, as for the module interface. Preserve bool
# for its additional byte normalization in an iterator.
TYPES = {
    "bool": "b", "_Bool": "b",
    "s8": "a", "__s8": "a", "signed char": "a",
    "u8": "h", "__u8": "h", "unsigned char": "h",
    "s16": "s", "__s16": "s", "short": "s",
    "u16": "t", "__u16": "t", "unsigned short": "t",
    "s32": "i", "__s32": "i", "int": "i", "signed int": "i",
    "u32": "j", "__u32": "j", "unsigned": "j", "unsigned int": "j",
    "long": "l", "long int": "l", "unsigned long": "m", "size_t": "m",
    "s64": "x", "__s64": "x", "long long": "x",
    "u64": "y", "__u64": "y", "unsigned long long": "y",
    "signed": "i", "short int": "s", "signed short": "s", "signed short int": "s",
    "unsigned short int": "t", "signed long": "l", "signed long int": "l",
    "unsigned long int": "m", "signed long long": "x", "long long int": "x",
    "signed long long int": "x", "unsigned long long int": "y",
    "phys_addr_t": "y", "resource_size_t": "y", "dma_addr_t": "y",
    # Fixed arm64 aliases from Linux 5.10 types.h, asm-generic/posix_types.h
    # and the scalar time, networking and memory interfaces.
    "int8_t": "a", "uint8_t": "h", "int16_t": "s", "uint16_t": "t",
    "int32_t": "i", "uint32_t": "j", "int64_t": "x", "uint64_t": "y",
    "umode_t": "t", "mode_t": "j", "dev_t": "j", "pid_t": "i",
    "uid_t": "j", "gid_t": "j", "clockid_t": "i", "key_t": "i",
    "gfp_t": "j", "slab_flags_t": "j", "fmode_t": "j", "__poll_t": "j",
    "ino_t": "m", "pgoff_t": "m", "uintptr_t": "m", "ptrdiff_t": "l",
    "vm_flags_t": "m", "irq_hw_number_t": "m", "netdev_features_t": "y",
    "sector_t": "y", "blkcnt_t": "y", "ktime_t": "x", "time64_t": "x",
    "__be16": "t", "__le16": "t", "__be32": "j", "__le32": "j",
    "__be64": "y", "__le64": "y", "__sum16": "t", "__wsum": "j",
    "loff_t": "x", "ssize_t": "l", "off_t": "l", "clock_t": "l",
    "uint": "j", "ulong": "m", "ushort": "t",
}
ADDRESS_CONFIG = {
    "phys_addr_t": "CONFIG_PHYS_ADDR_T_64BIT=y",
    "resource_size_t": "CONFIG_PHYS_ADDR_T_64BIT=y",
    "dma_addr_t": "CONFIG_ARCH_DMA_ADDR_T_64BIT=y",
}
TRIVIA = re.compile(
    r'''/\*.*?\*/|//[^\n]*|"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*' ''',
    re.VERBOSE | re.DOTALL,
)
IDENTIFIER = r"[A-Za-z_][A-Za-z_0-9]*"
# These tokens become suffixes of __traceiter_ and may begin with
# digits. Parameter names still have to be ordinary identifiers.
EVENT_SUFFIX = r"[A-Za-z_0-9]+"
EVENT = re.compile(
    r"\b(?:(?:TRACE_EVENT(?:_FN|_CONDITION|_FN_COND)?|DECLARE_(?:RESTRICTED_)?HOOK"
    r"|DECLARE_TRACE(?:_CONDITION)?|DEFINE_TRACE)\s*\("
    rf"|DEFINE_EVENT(?:_PRINT|_CONDITION|_FN)?\s*\(\s*{EVENT_SUFFIX}\s*,"
    rf")\s*({EVENT_SUFFIX})\s*,\s*"
)
# Match one named function pointer, with a flat list of ordinary C types.
TRACE_TYPE = rf"{IDENTIFIER}(?:\s+{IDENTIFIER})*(?:\s*\*+(?:\s*{IDENTIFIER})?)?"
TRACE_PARAMETERS = rf"\(\s*{TRACE_TYPE}(?:\s*,\s*{TRACE_TYPE})*\s*\)"
TRACE_FUNCTION = rf"\(\s*\*\s*{IDENTIFIER}\s*\)\s*{TRACE_PARAMETERS}"
EXPLICIT = re.compile(
    rf"TP_PROTO\s*\(([^()]*(?:{TRACE_FUNCTION}[^()]*)?)\)\s*,\s*"
    r"TP_ARGS\s*\(([^()]*)\)\s*[,)]"
)
TRACE_CALLBACK = re.compile(
    rf"(?:^|(?<=,))\s*(?:void|bool|int|long|unsigned(?: int| long)?)\s*"
    rf"\(\s*\*\s*({IDENTIFIER})\s*\)\s*{TRACE_PARAMETERS}\s*(?=,|$)"
)


def scalar_type(name, config):
    if name in ADDRESS_CONFIG and ADDRESS_CONFIG[name] not in config:
        return None
    return TYPES.get(name)


def scalar(parameter, argument, config, aliases):
    """Accept a named integer or a spelled-out pointer, including a struct pointer."""
    if not re.fullmatch(IDENTIFIER, argument):
        return None
    name = re.search(r"\b" + argument + r"$", parameter)
    if not name:
        return None
    spelling = parameter[:name.start()].strip()
    if aliases is not None:
        spelling = re.sub(r"\*\s*const$", "*", spelling)
        if "*" not in spelling:
            spelling = spelling.removeprefix("const ")
    if re.fullmatch(r"(?:[A-Za-z_]\w* )*[A-Za-z_]\w*\s*\*[\s*]*", spelling):
        return "Pv"
    code = scalar_type(spelling, config)
    if code or aliases is None or spelling in ADDRESS_CONFIG:
        return code
    return aliases.get(spelling)


def signature(match, config, aliases):
    if not match:
        return None
    proto = match[1]
    if aliases is not None and "(" in proto:
        # A callback occupies one register. Its inner commas do not
        # separate trace arguments. Still check the name against TP_ARGS.
        proto = TRACE_CALLBACK.sub(r"void *\1", proto)
    parameters = [" ".join(p.split()) for p in proto.split(",")]
    arguments = [a.strip() for a in match[2].split(",")]
    if not 1 <= len(arguments) <= 7 or len(set(arguments)) != len(arguments):
        return None
    if len(parameters) != len(arguments):
        return None
    result = "iPv"  # int __traceiter_name(void *__data, proto)
    bools = 0
    for index, (parameter, argument) in enumerate(zip(parameters, arguments), 1):
        code = scalar(parameter, argument, config, aliases)
        if not code:
            return None
        if code == "b":
            bools |= 1 << index
        result += code
    return result, bools


# A wrapper must repeat the class signature in the same header. A
# condition can select when to emit the event but cannot supply its types.
CLASS = re.compile(rf"\bDECLARE_EVENT_CLASS\s*\(\s*({IDENTIFIER})\s*,\s*")
PREDICATE = rf"{IDENTIFIER}[ \t]*\([ \t]*{IDENTIFIER}(?:[ \t]*,[ \t]*{IDENTIFIER})*[ \t]*\)"
WRAPPER = re.compile(
    rf"(?m)^[ \t]*#[ \t]*define[ \t]+({IDENTIFIER})\([ \t]*({IDENTIFIER})[ \t]*"
    rf"(?:,[ \t]*({IDENTIFIER})[ \t]*)?\)[ \t]+DEFINE_EVENT(_CONDITION)?"
    rf"[ \t]*\([ \t]*({IDENTIFIER})[ \t]*,[ \t]*\2[ \t]*,[ \t]*"
    r"(TP_PROTO[ \t]*\([^()\n]*\)[ \t]*,[ \t]*TP_ARGS[ \t]*\([^()\n]*\))"
    r"(?(4)[ \t]*,[ \t]*TP_CONDITION[ \t]*\(([^\n]*)\))[ \t]*\)[ \t]*;?[ \t]*$"
)
DIRECTIVE = re.compile(rf"(?m)^[ \t]*#[ \t]*(?:define|undef)[ \t]+({IDENTIFIER})\b")
INSTANCE = re.compile(
    rf"(?m)^[ \t]*({IDENTIFIER})[ \t]*\([ \t]*({EVENT_SUFFIX})[ \t]*"
    rf"(?:,[ \t]*({PREDICATE})[ \t]*)?\)[ \t]*;[ \t]*$"
)
RCU = re.compile(
    r"(?m)^[ \t]*#ifdef[ \t]+CONFIG_RCU_TRACE\s+"
    r"#define[ \t]+TRACE_EVENT_RCU[ \t]+TRACE_EVENT\s+"
    r"#else\s+#define[ \t]+TRACE_EVENT_RCU[ \t]+TRACE_EVENT_NOP\s+#endif[ \t]*$"
)


def wrapped_events(raw, text, config, aliases):
    if "DEFINE_EVENT" not in raw:
        return
    wrappers = list(WRAPPER.finditer(raw))
    if not wrappers:
        return
    defs = Counter(DIRECTIVE.findall(raw))
    classes = {}
    for item in CLASS.finditer(text):
        args = EXPLICIT.match(text, item.end())
        shape = tuple(" ".join(x.split()) for x in args.groups()) if args else None
        agree(classes, item[1], shape)
    names = {}
    for wrapper in wrappers:
        macro, name, cond, _, group, proto, test = wrapper.groups()
        if cond:
            if (cond in (name, group) or re.search(rf"\b{cond}\b", proto)
                    or not test or not re.fullmatch(
                        rf"{cond}|{PREDICATE}\s*&&\s*\(\s*{cond}\s*\)", test.strip())):
                continue
        elif test is not None and not re.fullmatch(PREDICATE, test.strip()):
            continue
        args = EXPLICIT.fullmatch(proto + ")")
        if (not args or defs[macro] != 1 or name == group or
                re.search(rf"\b{name}\b", proto) or
                tuple(" ".join(x.split()) for x in args.groups()) != classes.get(group)):
            continue
        names[macro] = (wrapper.end(), signature(args, config, aliases), bool(cond))
    for call in INSTANCE.finditer(text):
        item = names.get(call[1])
        if item and call.start() >= item[0] and bool(call[3]) == item[2]:
            yield call[2], item[1]


def declarations(headers, config=(), aliases=None):
    """Do not choose between conflicting conditional definitions."""
    candidates = {}
    for header in sorted(headers):
        text = header.read_text(encoding="utf-8", errors="replace").replace("\\\n", "")
        raw = TRIVIA.sub(" ", text)
        # Preserve offsets so an invocation must follow its definition.
        text = re.sub(r"(?m)^[ \t]*#.*$", lambda m: " " * len(m[0]), raw)
        if aliases is not None:
            for name, code in wrapped_events(raw, text, config, aliases):
                agree(candidates, name, (*code, False) if code else None)
            if ("CONFIG_RCU_TRACE=y" in config and "TRACE_EVENT_RCU" in raw and
                    RCU.search(raw) and DIRECTIVE.findall(raw).count("TRACE_EVENT_RCU") == 2):
                text = re.sub(r"\bTRACE_EVENT_RCU(?=\s*\()", "TRACE_EVENT", text)
        for event in EVENT.finditer(text):
            code = signature(EXPLICIT.match(text, event.end()), config, aliases)
            if code:
                code = (*code, event[0].startswith("DECLARE_RESTRICTED_HOOK"))
            agree(candidates, event[1], code)
    return [(name, *code) for name, code in sorted(candidates.items()) if code]


# Public prototypes retain the source-level type until CFI agreement
# has been checked, including the struct tag and pointer qualifiers.
SPECIAL_TYPES = {"void": "v", "char": "c"}
PUBLIC_FUNCTION = re.compile(
    rf"([\w\s*]+?)(?<!\w)({IDENTIFIER})\s*\((.*)\)\s*", re.ASCII
)
PUBLIC_TYPE = re.compile(
    rf"(?:(const) )?(struct {IDENTIFIER}|" +
    "|".join(sorted(TYPES | SPECIAL_TYPES, key=len, reverse=True)) +
    rf")( const)?((?: \*){{0,3}})(?: ({IDENTIFIER}))?"
)
KEYWORDS = set("int short char unsigned signed long struct union enum static "
               "const void extern volatile register restrict float double "
               "_Complex _Imaginary __int128 __int128_t __uint128_t".split())


def public_type(spelling, result, config):
    text = " ".join(spelling.replace("*", " * ").split())
    text = re.sub(r" (?:__user|__iomem|__percpu|__rcu)(?= \*)", "", text)
    match = PUBLIC_TYPE.fullmatch(text)
    if not match:
        return None
    prefix, name, suffix, pointers, identifier = match.groups()
    if (result and identifier) or identifier in KEYWORDS or (prefix and suffix):
        return None
    if name.startswith("struct "):
        if not pointers:
            return None
        tag = name[7:]
        code = f"{len(tag)}{tag}"
    else:
        code = SPECIAL_TYPES.get(name) or scalar_type(name, config)
        if not code:
            return None
    if not pointers and (code == "c" or (code == "v" and not result)):
        return None
    qualifiers = "K" if pointers and (prefix or suffix) else ""
    return "P" * pointers.count("*") + qualifiers + code


def public_signature(result, parameters, config):
    ret = public_type(result, True, config)
    if not ret:
        return None
    if parameters.strip() == "void":
        return ret + "v"
    args = [public_type(arg, False, config) for arg in parameters.split(",")]
    if len(args) > 8 or not all(args):
        return None
    return ret + "".join(args)


# These types retain the machine ABI only. Do not use a pointee erased
# here as evidence that two complete source prototypes are identical.
POINTER = re.compile(
    rf"(?:(?:const|volatile) )*(?:(?:struct|union|enum) )?({IDENTIFIER})"
    rf"(?: (?:const|volatile|__user|__percpu|__iomem|__rcu))*"
    rf"(?: \*(?: (?:const|volatile|__rcu))*)+(?: ({IDENTIFIER}))?"
)
CALLBACK = re.compile(
    rf"(?:(?<=,)|^)\s*[\w*][\w\s*]*\(\s*\*\s*(?:{IDENTIFIER})?\s*\)"
    r"\s*\([^()]*\)\s*(?=,|$)"
)
ANNOTATION = re.compile(
    r"\b(?:__init|__exit|__ref|__cold|__must_check|noinline|notrace|noinstr|__sched"
    r"|__net_init|__net_exit|__meminit|__memexit|__noreturn"
    r"|asmlinkage|__kprobes|__attribute_const__|__visible|__pure)\b"
)


# Resolve aliases only for a directly corroborated register signature. For
# enums, require an ordinary unpacked definition and an explicit 32-bit
# range. Never expand macros or interpret directives in the build tree.
ENUM = re.compile(
    rf"\b(typedef\s+)?enum(?:\s+({IDENTIFIER}))?\s*\{{([^{{}}]*)\}}\s*([^;{{}}]*);"
)
ENUM_ITEM = re.compile(rf"({IDENTIFIER})(?:\s*=\s*(.+))?", re.DOTALL)
ENUM_LITERAL = re.compile(r"(-?)(0[xX][0-9a-fA-F]{1,9}|0|[1-9][0-9]{0,9})([uU]?)")
ENUM_OFFSET = re.compile(
    rf"({IDENTIFIER})\s*\+\s*({IDENTIFIER}|0|[1-9][0-9]{{0,9}})"
)
ENUM_SHIFT = re.compile(
    r"(?P<paren>\(\s*)?(0|[1-9][0-9]{0,9})([uU]?)\s*<<\s*(0|[1-9][0-9]?)(?(paren)\s*\))"
)
TYPEDEF = re.compile(rf"typedef (.+?[ *])({IDENTIFIER})")
CALLBACK_ALIAS = re.compile(rf"typedef [\w *]+\(\s*\*\s*({IDENTIFIER})\s*\)\s*\([^()]*\)")
ALIAS = re.compile(rf"(?:const )?((?:enum )?{IDENTIFIER})(?: ({IDENTIFIER}))?")
BOUND = rf"(?:[1-9][0-9]*|{IDENTIFIER})"
DIMENSIONS = rf"(?:\s*\[\s*{BOUND}\s*\])+"
ARRAY_POINTER = re.compile(
    rf"([\w *]+?)\(\s*\*\s*(?:const\s+)?({IDENTIFIER})\s*\){DIMENSIONS}", re.ASCII
)
ARRAY_PARAMETER = re.compile(
    rf"([\w *]+[ *])({IDENTIFIER})\s*\[\s*{BOUND}?\s*\]{DIMENSIONS}", re.ASCII
)


def row_pointer(match, config):
    # Both T (*p)[N] and a parameter T p[][N] pass a row address.
    # Check the element spelling, but never use a bound as a layout
    # or treat the erased pointer as a source-level type match.
    if match[2] in KEYWORDS:
        return None
    pointer = public_type(match[1] + " *", True, config)
    if pointer and pointer not in ("Pv", "PKv"):
        return "Pv"
    return None


def enum_register(values):
    value, negative, high = -1, False, False
    previous = {}
    for item in values.rstrip().removesuffix(",").split(","):
        m = ENUM_ITEM.fullmatch(item.strip())
        if not m:
            return None
        name, expr = m.groups()
        if name in previous or name in KEYWORDS:
            return None
        if not expr:
            value += 1
        elif expr in previous:
            # An alias can reset the following implicit sequence.
            value = previous[expr]
        elif offset := ENUM_OFFSET.fullmatch(expr):
            # A range can start at a previous state plus a constant
            # or another state from this enum. Keep the sum in int.
            base = previous.get(offset[1])
            delta = int(offset[2]) if offset[2].isdigit() else previous.get(offset[2])
            if base is None or delta is None or base < 0 or delta < 0:
                return None
            value = base + delta
            if value >= 1 << 31:
                return None
        elif "|" in expr:
            # Timer modes combine flags from this same enum. A union of
            # nonnegative 32-bit values has the same bits after promotion.
            value = 0
            for operand in expr.split("|"):
                flag = previous.get(operand.strip())
                if flag is None or flag < 0:
                    return None
                value |= flag
        elif literal := ENUM_LITERAL.fullmatch(expr):
            minus, digits, unsigned = literal.groups()
            value = int(digits, 0)
            if value >= 1 << 32:
                return None
            # On arm64 a high-bit hex literal has type unsigned int.
            # Decimal literals without a suffix use signed long instead.
            if minus:
                if unsigned or (digits.startswith(("0x", "0X")) and value >= 1 << 31):
                    value = -value & 0xffffffff
                else:
                    value = -value
        elif shift := ENUM_SHIFT.fullmatch(expr):
            _, left, unsigned, count = shift.groups()
            bits = 32 if unsigned else 31
            if int(count) >= bits:
                return None
            value = int(left) << int(count)
            if value >= 1 << bits:
                return None
        else:
            return None
        if not -(1 << 31) <= value < 1 << 32:
            return None
        previous[name] = value
        negative |= value < 0
        high |= value >= 1 << 31
    if negative and high:
        return None
    return "i" if negative else "j"


def agree(table, name, code):
    if table.setdefault(name, code) != code:
        table[name] = None


def add_typedef(aliases, links, decl, config):
    if match := CALLBACK_ALIAS.fullmatch(decl):
        agree(aliases, match[1], "Pv")
    elif match := ARRAY_POINTER.fullmatch(decl.removeprefix("typedef ")):
        agree(aliases, match[2], row_pointer(match, config))
    elif match := TYPEDEF.fullmatch(decl):
        raw = " ".join(re.sub(r"\b__bitwise\b", "", match[1]).split())
        code = register_type(raw, True, config)
        if not code:
            target = ALIAS.fullmatch(raw)
            if (target and not target[2] and target[1] not in KEYWORDS and
                    target[1] not in TYPES):
                agree(links, match[2], target[1])
                return
        if code and code.startswith("P"):
            code = "Pv"
        agree(aliases, match[2], code if code != "v" else None)


def resolve_aliases(aliases, links):
    # Follow only simple typedef names. Process each edge once, with
    # conflicting definitions, cycles and unresolved chains left unknown.
    for key in links:
        if key in aliases or key in TYPES:
            aliases[key] = None
    for key in links:
        path = []
        while key in links and key not in aliases:
            path.append(key)
            aliases[key] = None
            key = links[key]
        for node in path:
            aliases[node] = aliases.get(key)


def register_type(text, result, config, aliases=None):
    if result:
        text = ANNOTATION.sub(" ", text)
    elif "[" in text:
        decl = " ".join(text.split())
        if match := ARRAY_POINTER.fullmatch(decl) or ARRAY_PARAMETER.fullmatch(decl):
            return row_pointer(match, config)
        # An array parameter passes the address of its first element.
        text = re.sub(rf"\b{IDENTIFIER}\s*\[\s*(?:[0-9]*|{IDENTIFIER})\s*\]\s*$", "*", text)
    code = public_type(text, result, config)
    if code:
        return code
    normalized = " ".join(text.replace("*", " * ").split())
    # The intervening const in a pointer to a constant pointer is part
    # of the source type. Only the register layout may ignore it.
    plain = normalized.replace("* const *", "* *")
    if plain != normalized and public_type(plain, result, config):
        return "Pv"
    if aliases and (alias := ALIAS.fullmatch(normalized)):
        if (alias[2] in KEYWORDS or alias[1] in KEYWORDS or alias[1] in TYPES or
                (result and alias[2])):
            return None
        return aliases.get(alias[1])
    match = POINTER.fullmatch(normalized)
    if not match or match[1] in KEYWORDS or match[2] in KEYWORDS:
        return None
    if result and match[2]:
        return None
    return "Pv"


def register_signature(result, parameters, config, aliases):
    ret = register_type(result, True, config, aliases)
    if not ret:
        return None
    if parameters.strip() == "void":
        return ret + "v"
    parameters = CALLBACK.sub("void *", parameters)
    args = [register_type(p, False, config, aliases) for p in parameters.split(",")]
    if len(args) > 8 or not all(args):
        return None
    return ret + "".join(args)


def c_declarations(raw):
    """Remove a paired C++ linkage guard without entering other brace scopes."""
    if '__cplusplus' not in raw or '"C"' not in raw:
        return TRIVIA.sub(" ", raw)
    text = TRIVIA.sub(lambda m: '"C"' if m[0] == '"C"' else " ", raw)
    fence = re.compile(
        r'(?m)^[ \t]*#[ \t]*ifdef[ \t]+__cplusplus[ \t]*\n'
        r'[ \t]*(extern[ \t]+"C"[ \t]*\{|\})[ \t]*\n'
        r'[ \t]*#[ \t]*endif[ \t]*$'
    )
    pair = fence.findall(text)
    if len(pair) == 2 and pair[0].startswith("extern") and pair[1] == "}":
        text = fence.sub("#;", text)
    return text.replace('"C"', " ")


def paired_prototypes(lines, text):
    # Trace printers declare a function and a format array together. The
    # previous two definitions must each describe just a name, and their
    # only inputs must be literal suffixes. Never substitute into a type.
    prefix = re.compile(rf"#\s*define\s+({IDENTIFIER})\(({IDENTIFIER})\)\s+({IDENTIFIER})##\2")
    pair = re.compile(
        rf"#\s*define\s+({IDENTIFIER})\(({IDENTIFIER})\)\s+"
        rf"([\w *]+? )({IDENTIFIER})\(\2\)(\([^()#;{{}}]*\));\s*"
        rf"extern const char ({IDENTIFIER})\(\2\)\[\]"
    )
    names = {}
    counts = Counter(DIRECTIVE.findall(text))
    for i, raw in enumerate(lines):
        line = " ".join(raw.split())
        if not line:
            continue
        if match := prefix.fullmatch(line):
            if counts[match[1]] == 1 and match[2] != match[3]:
                names[match[1]] = match[3]
                continue
        if len(names) == 2 and len(line) <= 1024 and (match := pair.fullmatch(line)):
            macro, arg, result, function, params, array = match.groups()
            if (counts[macro] == 1 and function in names and array in names and
                    names[function] != names[array] and
                    arg not in {function, array} and
                    not re.search(rf"\b{arg}\b", result + params)):
                call = re.compile(rf"{macro}\s*\(\s*({IDENTIFIER})\s*\)\s*;")
                for j in range(i + 1, len(lines)):
                    invocation = lines[j].strip()
                    if not invocation:
                        continue
                    actual = call.fullmatch(invocation)
                    if (not actual or counts[actual[1]] or
                            counts[names[function] + actual[1]] or counts[names[array] + actual[1]]):
                        break
                    lines[j] = result + names[function] + actual[1] + params + ";"
        names.clear()


def prototype_groups(text):
    """Recognize adjacent declarations like BFQ's mark, clear and test helpers."""
    if "##" not in text:
        return text
    counts = Counter(re.findall(rf"(?m)^[ \t]*#[ \t]*define[ \t]+({IDENTIFIER})", text))
    definition = re.compile(rf"#\s*define\s+({IDENTIFIER})\(({IDENTIFIER})\)\s+(.+;)")
    invocation = re.compile(rf"({IDENTIFIER})\s*\(\s*({IDENTIFIER})\s*\)\s*;")
    lines = text.split("\n")
    if "extern const char" in text:
        paired_prototypes(lines, text)
    for i, line in enumerate(lines):
        if "##" not in line or not (match := definition.fullmatch(line.strip())):
            continue
        macro, parameter, body = match.groups()
        if counts[macro] != 1 or len(body) > 1024:
            continue
        # One literal suffix per function name. Never substitute a type,
        # expand a nested macro or interpret a function body.
        paste = "##" + parameter
        for decl in body[:-1].split(";"):
            head, _, args = decl.partition("(")
            if (not head.rstrip().endswith(paste) or decl.count("#") != 2 or
                    re.search(rf"\b{parameter}\b", decl.replace(paste, "")) or
                    "(" in args or not PUBLIC_FUNCTION.fullmatch(decl.replace(paste, ""))):
                break
        else:
            for j in range(i + 1, len(lines)):
                call = lines[j].strip()
                if not call:
                    continue
                actual = invocation.fullmatch(call)
                if not actual or actual[1] != macro:
                    break
                lines[j] = body.replace(paste, actual[2])
    return "\n".join(lines)


UAPI_ENDINGS = re.compile(
    rf"(?m)^([ \t]*enum\s+{IDENTIFIER}\s*\{{)([^#;{{}}]*,)\s*"
    r"^[ \t]*#[ \t]*ifn?def[ \t]+__KERNEL__[ \t]*\n([^#;{}]+)"
    r"^[ \t]*#[ \t]*else[ \t]*\n([^#;{}]+)"
    r"^[ \t]*#[ \t]*endif[ \t]*\n(?=\s*}\s*;)"
)


def common_uapi_layout(match):
    # Only the register code leaves this parser. Require both complete
    # declarations to yield it independently, without choosing a target.
    tag, prefix, left, right = match.groups()
    code = enum_register(prefix + left)
    if code and code == enum_register(prefix + right):
        return tag + prefix + left
    return match[0]


def uapi_enums(path, aliases):
    """Read plain file-scope enum tags behind a conventional include guard."""
    raw = path.read_text(encoding="utf-8", errors="replace").replace("\\\n", "")
    text = TRIVIA.sub(" ", raw)
    guard = re.fullmatch(
        rf"\s*#\s*ifndef[ \t]+({IDENTIFIER})[ \t]*\n"
        r"\s*#\s*define[ \t]+\1[ \t]*\n(.*)\n[ \t]*#[ \t]*endif\s*", text, re.DOTALL
    )
    if not guard or guard[1] == "__KERNEL__":
        return
    # Do not infer a kernel configuration from a userspace interface.
    # Ignore nested branches and keep directives as declaration boundaries.
    lines = []
    depth = 0
    for line in UAPI_ENDINGS.sub(common_uapi_layout, guard[2]).splitlines():
        if line.lstrip().startswith("#"):
            directive = line.lstrip()[1:].lstrip()
            if re.match(r"if(?:n?def)?\b", directive):
                depth += 1
            elif re.match(r"endif\b", directive):
                if not depth:
                    return
                depth -= 1
            elif not depth and re.match(r"(?:else|elif|pragma)\b", directive):
                return
            lines.append("#;")
        elif not depth:
            lines.append(line)
    if depth:
        return
    tokens = rf"(?m)^[ \t]*enum\s+({IDENTIFIER})\s*\{{([^{{}}]*)\}}\s*;|[{{}}]"
    for item in re.finditer(tokens, "\n".join(lines)):
        if item[1]:
            if not depth:
                agree(aliases, "enum " + item[1], enum_register(item[2]))
        else:
            depth += 1 if item[0] == "{" else -1


def header_prototypes(headers, config=(), registers=None, aliases=None, uapi=None):
    """Collect complete prototypes and optionally track register-only agreement."""
    choices, links, pending = {}, {}, []
    if aliases is None:
        aliases = {}
    for path in headers:
        text = path.read_text(encoding="utf-8", errors="replace").replace("\\\n", "")
        text = c_declarations(text)
        if registers is not None:
            if uapi and "uapi/linux/" in text:
                for name in re.findall(r"(?m)^[ \t]*#[ \t]*include\s*<(uapi/linux/[^>\n]+)>", text):
                    # Only paths enumerated under the build's source root.
                    # No userspace function prototype or typedef is imported.
                    if interface := uapi.pop(name, None):
                        uapi_enums(interface, aliases)
            text = prototype_groups(text)
        # Never join fragments on opposite sides of a directive. Skip
        # function bodies and aggregate fields.
        text = re.sub(r"(?m)^[ \t]*#.*$", "#;", text)
        if registers is not None:
            for typedef, tag, values, suffix in ENUM.findall(text):
                name = suffix.strip()
                direct = (typedef and re.fullmatch(IDENTIFIER, name) and
                          name not in KEYWORDS and name != "__packed")
                code = enum_register(values) if not name or direct else None
                if tag:
                    agree(aliases, "enum " + tag, code)
                if direct:
                    agree(aliases, name, code)
        depth = 0
        for part in re.split(r"([{}])", text):
            if part == "{":
                depth += 1
            elif part == "}":
                depth -= 1
            elif depth == 0:
                for decl in part.split(";")[:-1]:
                    if len(decl) > 1024 or ("(" not in decl and "typedef" not in decl):
                        continue
                    decl = " ".join(decl.split()).removeprefix("extern ")
                    if decl.startswith("typedef "):
                        if registers is not None:
                            add_typedef(aliases, links, decl, config)
                        continue
                    match = PUBLIC_FUNCTION.fullmatch(decl)
                    if not match:
                        continue
                    result, name, parameters = match.groups()
                    code = public_signature(result, parameters, config)
                    agree(choices, name, code)
                    if registers is not None:
                        if code:
                            agree(registers, name, code)
                        else:
                            pending.append((name, result, parameters))
    resolve_aliases(aliases, links)
    for name, result, parameters in pending:
        agree(registers, name, register_signature(result, parameters, config, aliases))
    return {name: code for name, code in choices.items() if code}


def module_versions(path):
    """Restrict version checks to unique exports of the linked kernel."""
    versions = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        fields = line.split("\t")
        if len(fields) < 2:
            continue
        crc, name = fields[:2]
        if (len(fields) != 5 or name in versions or fields[2] != "vmlinux"
                or fields[3] not in ("EXPORT_SYMBOL", "EXPORT_SYMBOL_GPL")
                or not re.fullmatch(r"0x[0-9a-fA-F]{8}", crc) or not int(crc, 16)
                or (fields[4] and not re.fullmatch(IDENTIFIER, fields[4]))):
            versions[name] = None
        else:
            versions[name] = (int(crc, 16), fields[4])
    return {name: version for name, version in versions.items() if version}


def component_rules(build):
    # A child may contribute an object to an archive built in its parent.
    # Use only the filenames. Never execute or interpret a build command.
    trees = ("arch/arm64", "block", "certs", "crypto", "drivers", "fs", "init",
             "io_uring", "ipc", "kernel", "lib", "mm", "net", "security",
             "sound", "usr", "virt")
    for tree in trees:
        for rule in sorted((build / tree).rglob(".*.cmd")):
            if rule.name != ".built-in.a.cmd" and not rule.name.endswith(".o.cmd"):
                continue
            if not rule.is_symlink() and rule.is_file():
                yield rule.relative_to(build)


def component_headers(build):
    for component in sorted({rule.parent for rule in component_rules(build)}):
        directory = build / "source" / component
        if not directory.is_symlink():
            for path in directory.glob("*.h"):
                if path.is_file() and not path.is_symlink():
                    yield path


def component_sources(build):
    for rule in component_rules(build):
        if not rule.name.endswith(".o.cmd"):
            continue
        stem = rule.name[1:-len(".o.cmd")]
        if not stem:
            continue
        path = build / "source" / rule.with_name(stem + ".c")
        if path.is_file() and not path.is_symlink() and not path.parent.is_symlink():
            yield path


BPF_HELPER = re.compile(rf"BPF_CALL_([0-5])\s*\(\s*(bpf_{IDENTIFIER})\s*((?:,[^(){{}};]+)?)\)")


def function_definitions(text, bpf=False):
    """Yield explicit top-level function declarators immediately before a body."""
    text = re.sub(r"(?m)^[ \t]*#.*$", "#;", text)
    depth = 0
    parts = re.split("([{}])", text)
    for i in range(1, len(parts), 2):
        if parts[i] == "}":
            depth -= 1
            continue
        depth += 1
        if depth != 1:
            continue
        decl = parts[i - 1].rpartition(";")[2].strip()
        if decl.endswith(")") and len(decl) <= 1024:
            decl = " ".join(decl.split())
            match = PUBLIC_FUNCTION.fullmatch(decl)
            if match:
                yield match.groups()
            elif bpf and (wrapper := BPF_HELPER.fullmatch(decl)):
                # Linux filter.h defines the external register wrapper
                # separately from its typed, inline implementation.
                # __BPF_REG pads even a zero-argument helper to five u64s.
                args = wrapper[3].split(",")[1:]
                if (len(args) == 2 * int(wrapper[1]) and
                        all(t.strip() for t in args[::2]) and
                        all(re.fullmatch(IDENTIFIER, n.strip()) for n in args[1::2])):
                    yield "u64", wrapper[2], "u64, u64, u64, u64, u64"


def source_definitions(build, config, aliases, public, direct=None, owners=None):
    """Bind a single explicit definition to its translation unit.

    Zero denotes external linkage. For static functions keep a unit number,
    without storing a build path or an address in the pack.
    """
    headers = {name: code for name, crc, code, direct, _ in public if not crc and not direct}
    excluded = {name for name, *_ in public}
    symvers = build / "Module.symvers"
    if symvers.is_file():
        excluded.update(module_versions(symvers))
    definitions = {}
    external = {}
    for unit, path in enumerate(component_sources(build), 1):
        text = path.read_text(encoding="utf-8", errors="replace").replace("\\\n", "")
        text = TRIVIA.sub(" ", text)
        # Only locals used as values can corroborate a CFI jump slot.
        # Keep the others separate so they can never validate a unit.
        values = set(re.findall(rf"\b({IDENTIFIER})\b(?!\s*\()", text))
        bpf = "CONFIG_BPF_SYSCALL=y" in config and "BPF_CALL_" in text
        for result, name, parameters in function_definitions(text, bpf):
            if name in definitions:
                definitions[name] = None
                external.pop(name, None)
                continue
            definitions[name] = None
            words = result.split()
            local = "static" in words
            weak = "__weak" in words
            if weak:
                if local or words.count("__weak") != 1:
                    continue
                words.remove("__weak")
                spelling = ANNOTATION.sub(" ", " ".join(words))
                code = public_signature(spelling, parameters, config)
                if not code or headers.get(name) != code:
                    continue
            else:
                if name in excluded:
                    if not local:
                        code = register_signature(result, parameters, config, aliases)
                        if code:
                            external[name] = (code, unit)
                    continue
                result = result.removeprefix("static ")
                code = register_signature(result, parameters, config, aliases)
                if not code:
                    continue
            definitions[name] = (code, unit if local else 0, weak, local and name not in values)
    for name, definition in sorted(definitions.items()):
        if not definition:
            continue
        code, unit, weak, internal = definition
        if internal:
            if direct is not None:
                direct.append((name, code, unit))
        else:
            yield name, code, unit, weak
    if owners is not None and direct:
        units = {unit for _, _, unit in direct}
        for name, (code, unit) in sorted(external.items()):
            if unit in units:
                owners.append((name, code, unit))


def libfdt_headers(build):
    # Kbuild compiles this library through a C wrapper. Its declarations
    # live outside the component directory, alongside the included C file.
    rule = build / "lib/.fdt.o.cmd"
    source = build / "source"
    wrapper = source / "lib/fdt.c"
    directory = source / "scripts/dtc/libfdt"
    if (not rule.is_file() or rule.is_symlink() or not wrapper.is_file() or
            wrapper.is_symlink() or wrapper.parent.is_symlink() or
            not directory.resolve().is_relative_to(source.resolve())):
        return
    if not re.fullmatch(
            rb'\s*(?:#include <linux/libfdt_env\.h>\s+)?'
            rb'#include "\.\./scripts/dtc/libfdt/fdt\.c"\s*', wrapper.read_bytes()):
        return
    for name in ("libfdt.h", "libfdt_internal.h"):
        header = directory / name
        if header.is_file() and not header.is_symlink():
            yield header


def configured_versions(build, config):
    symvers = build / "Module.symvers"
    if "CONFIG_MODVERSIONS=y" in config and symvers.is_file():
        return module_versions(symvers)
    return {}


def compat_registers(root, arch, aliases):
    """Only the unconditional scalar typedef prefix shared by compat ABIs."""
    arm = arch / "asm/compat.h"
    generic = root / "asm-generic/compat.h"
    if any(p.is_symlink() or not p.is_file() for p in (arm, generic)):
        return
    text = c_declarations(arm.read_text(encoding="utf-8", errors="replace"))
    if not re.match(r"\s*#ifndef\s+__ASM_COMPAT_H\s+#define\s+__ASM_COMPAT_H\s+"
                    r"#include[ \t]+<asm-generic/compat\.h>[ \t]*\n", text):
        return
    text = c_declarations(generic.read_text(encoding="utf-8", errors="replace"))
    guard = re.fullmatch(r"\s*#ifndef\s+__ASM_GENERIC_COMPAT_H\s+"
                         r"#define\s+__ASM_GENERIC_COMPAT_H[ \t]*\n(.*)"
                         r"\n[ \t]*#endif\s*", text, re.DOTALL)
    if not guard:
        return
    counts = Counter(re.findall(IDENTIFIER, text))
    for line in guard[1].splitlines():
        if not line.strip():
            continue
        match = re.fullmatch(r"typedef\s+([su](?:8|16|32|64))\s+"
                             r"(compat_[a-z0-9_]+_t)\s*;", line.strip())
        if not match:
            break
        if counts[match[2]] == 1:
            agree(aliases, match[2], TYPES[match[1]])


def public_declarations(build, config, full=False, aliases=None, versions=None):
    root = build / "source/include"
    excluded = {"uapi", "trace", "generated", "config", "asm-generic"}
    headers = (h for h in root.rglob("*.h")
               if not h.is_symlink() and h.relative_to(root).parts[0] not in excluded)
    uapi = {}
    if full:
        uapi = {p.relative_to(root).as_posix(): p for p in (root / "uapi/linux").rglob("*.h")
                if p.is_file() and not p.is_symlink()}
        arch = build / "source/arch/arm64/include"
        if "CONFIG_COMPAT=y" in config:
            if aliases is None:
                aliases = {}
            compat_registers(root, arch, aliases)
        headers = [*headers, *(h for h in arch.rglob("*.h")
                              if not h.is_symlink() and h.relative_to(arch).parts[0] not in excluded)]
        headers.extend(component_headers(build))
        if "CONFIG_LIBFDT=y" in config:
            headers.extend(libfdt_headers(build))
    registers = {} if full else None
    rows = header_prototypes(headers, config, registers, aliases, uapi)
    direct = {name: code for name, code in (registers or {}).items()
              if code and name not in rows}
    if versions is None:
        versions = configured_versions(build, config)
    counts = Counter(rows.values())
    for name, code in sorted((rows | direct).items()):
        if full or counts[code] >= 2 or name in versions:
            crc, namespace = versions.get(name, (0, ""))
            yield name, crc, code, name in direct, namespace


def configuration(build, config):
    # The build already contains the exact gzip stream wrapped by IKCONFIG.
    # Do not recompress it. Tool versions and gzip headers can differ.
    path = build / "kernel/config_data.gz"
    if "CONFIG_IKCONFIG=y" not in config or not path.is_file():
        return 0, ""
    data = path.read_bytes()
    if gzip.decompress(data) != (build / ".config").read_bytes():
        raise ValueError("kernel/config_data.gz does not match .config")
    return len(data), ", ".join(str(n) for n in hashlib.sha256(data).digest())


def name_index(public, sources):
    """Index pack spellings once, including separate declarations of a name."""
    entries = {}
    for index, (name, *_) in enumerate(public, 1):
        entries[name] = (index, 0)
    for index, (name, *_) in enumerate(sources, 1):
        header, other = entries.get(name, (0, 0))
        if other:
            raise ValueError("ambiguous source definition")
        entries[name] = (header, index)

    # llvm::djbHash and linear probing. A zero pair terminates a miss.
    capacity = 1
    while 3 * len(entries) > 2 * capacity:
        capacity *= 2
    slots = [(0, 0, 0)] * capacity
    for name, pair in entries.items():
        slot = 5381
        for byte in name.encode("ascii"):
            slot = (slot * 33 + byte) & 0xffffffff
        digest = slot
        slot &= capacity - 1
        while slots[slot] != (0, 0, 0):
            slot = (slot + 1) & (capacity - 1)
        slots[slot] = (*pair, digest)
    return slots


def pack(build, output):
    release = (build / "include/config/kernel.release").read_text(encoding="ascii").strip()
    if len(release) > 64 or not re.fullmatch(
            r"5\.10\.\d+-android12-\d+-g[0-9a-f]{12,40}", release):
        raise ValueError("expected an unmodified Android 12 5.10 GKI release with revision")
    config = set((build / ".config").read_text(encoding="utf-8").splitlines())
    for option in ("ARM64", "64BIT", "TRACEPOINTS", "CFI_CLANG"):
        if f"CONFIG_{option}=y" not in config:
            raise ValueError(f"missing CONFIG_{option}=y")
    trace = build / "source/include/trace"
    headers = [h for group in ("events", "hooks") for h in (trace / group).glob("*.h")]
    rows = declarations(headers, config)
    if not rows:
        raise ValueError("no explicit scalar tracepoint prototypes in source/include/trace")
    size, digest = configuration(build, config)
    aliases = {}
    versions = configured_versions(build, config)
    public = list(public_declarations(build, config, bool(size), aliases, versions))
    basic = {name for name, *_ in rows}
    if size:
        headers.extend(component_headers(build))
        rows = declarations(headers, config, aliases)
        if not rows:
            raise ValueError("no unambiguous tracepoint prototypes")
    lines = [f'static constexpr llvm::StringLiteral Release("{release}");\n',
             'static constexpr TraceDeclaration Tracepoints[]{\n']
    for name, code, bools, restricted in rows:
        flag = "" if name in basic else ", true"
        lines.append(f'    {{"{name}", "{code}", {bools}, {str(restricted).lower()}{flag}}},\n')
    lines.append("};\n")
    lines.append(f'static constexpr size_t ConfigSize = {size};\n')
    lines.append(f'static constexpr std::array<uint8_t, 32> ConfigDigest{{{digest}}};\n')
    # A version may qualify a prototype from the ABI XML even if the
    # corresponding header declaration is absent or ambiguous.
    lines.append(f'static constexpr bool HasVersions = {str(bool(versions)).lower()};\n')
    lines.append('static constexpr ExportNamespace Qualified[]{\n')
    lines.append('    {"", "", 0u},\n')
    for name, (crc, namespace) in sorted(versions.items()):
        if namespace and re.fullmatch(IDENTIFIER, name):
            lines.append(f'    {{"{name}", "{namespace}", 0x{crc:08x}u}},\n')
    lines.append("};\n")
    lines.append('static constexpr GKIPrototype HeaderTypes[]{\n')
    # A trace-only fixture may have no qualifying public prototypes.
    lines.append('    {"", 0u, "", 0},\n')
    for name, crc, code, registers_only, _ in public:
        flag = ", true" if registers_only else ""
        lines.append(f'    {{"{name}", 0x{crc:08x}u, "{code}", 0{flag}}},\n')
    lines.append("};\n")
    direct, owners, sources = [], [], []
    if size:
        for name, code, unit, weak in source_definitions(
                build, config, aliases, public, direct, owners):
            role = "Weak" if weak else "Slot" if unit else "External"
            sources.append((name, code, unit, role))
        sources.extend((*entry, "Internal") for entry in direct)
        sources.extend((*entry, "Anchor") for entry in owners)
    lines.append('static constexpr SourceDefinition SourceTypes[]{\n')
    lines.append('    {"", "", 0, SourceDefinition::External},\n')
    for name, code, unit, role in sources:
        lines.append(f'    {{"{name}", "{code}", {unit}, SourceDefinition::{role}}},\n')
    lines.append("};\n")
    lines.append("static constexpr NameIndex Names[]{\n")
    for header, source, digest in name_index(public, sources):
        lines.append(f"    {{{header}, {source}, 0x{digest:08x}u}},\n" if header or source else "    {},\n")
    lines.append("};\n")
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text("".join(lines), encoding="ascii", newline="\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        pack(args.build, args.output)
    except (OSError, ValueError) as error:
        parser.error(str(error))
