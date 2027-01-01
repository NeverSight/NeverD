#!/usr/bin/env python3
"""Validate and run the IR reference behind `neverd ir`.

`resources/ir/` holds the reference the engine embeds: `common.json` (the
shared labels, groups, operand vocabulary, notes and the topics that explain the
notation) and `ops.json` (one entry for every operation LowIR and MedIR share,
and for MedIR's PHI). Every text in it exists in each interface language,
written ahead of time; nothing is generated when a reader asks. This tool keeps
that data honest.

  check     Validate the schema, the languages, the shared texts an entry names,
            the formulas and the cross references, and that every operation of
            include/neverd/ir/NdOps.h has an entry. Run the examples and
            check any recorded results.
  run       Execute each example with a small reference evaluator of the
            operations and compare the values it reaches with the `after` the
            example shows; `--write` records what the run produced.
  stats     Count the entries and examples.
  format    Rewrite the documents in their canonical layout.

An example is written in the notation of a LowIR row: `OPCODE out:size = in:size
...`, a name or a constant (`0x10`) with its size in bytes after the colon.
`before` gives the value of each name the operation reads, `[0x1000]:4` being
the four bytes of memory at 0x1000 (little-endian) and `pc` the address after
the instruction; `after` shows what the operation leaves in its output, in the
memory it writes, or in `pc` for a branch. Floating-point values are written as
decimal numbers (`1.5`, `nan`, `inf`) or as raw bits (`0x3fc00000`).

The evaluator needs nothing but Python.
"""
from __future__ import annotations

import argparse
import json
import math
import re
import struct
import sys
from fractions import Fraction
from pathlib import Path

try:
    import isa_help
except ModuleNotFoundError:  # imported as scripts.ir_help from the repository root
    from scripts import isa_help

REPOSITORY = Path(__file__).resolve().parents[1]
IR = REPOSITORY / "resources" / "ir"
ND_OPS = REPOSITORY / "include" / "neverd" / "ir" / "NdOps.h"
ENGINE = REPOSITORY / "lib" / "sdk" / "capi" / "IRHelp.cpp"

LANGUAGE_ORDER = isa_help.LANGUAGE_ORDER
DOCUMENTS = ("common", "ops")
# Operations the IR reference documents that are not in ND_OP_LIST: MedIR's PHI
# is a node of the SSA form, not an opcode the lifters emit.
EXTRA_OPERATIONS = ("PHI",)
LEVELS = ("low", "med")
ENTRY_KEYS = {"group", "levels", "summary", "operation", "inputs", "output", "notes", "examples", "see"}
INPUT_KEYS = {"name", "text", "variadic"}
EXAMPLE_KEYS = {"op", "before", "after", "note"}
TOPIC_KEYS = {"title", "body", "items", "see"}
REQUIRED_LABELS = (
    "group", "levels", "summary", "operation", "inputs", "output", "notes", "examples", "before", "after",
    "see_also", "fallback", "not_found", "list_header", "topics", "instance", "sizes",
)
OPCODE = re.compile(r"^[A-Z][A-Z0-9_]*$")
KEY = re.compile(r"^[a-z][a-z0-9_]*$")
NAME = re.compile(r"^[a-z][a-z0-9_]*$")
PLACEHOLDER = re.compile(r"\{([^{}]*)\}")


def load_documents():
    return {name: json.loads((IR / f"{name}.json").read_text(encoding="utf-8")) for name in DOCUMENTS}


def engine_opcodes():
    """The opcodes of ND_OP_LIST, in the engine's order."""
    text = ND_OPS.read_text(encoding="utf-8")
    block = re.search(r"#define ND_OP_LIST\(X\)(.*?)\n\n", text, re.S)
    return re.findall(r"X\((\w+)\)", block.group(1))


# --------------------------------------------------------------------------
# format
# --------------------------------------------------------------------------

ORDERS = {
    "common": ["schema_version", "languages", "labels", "groups", "group_order", "operands", "notes",
               "topic_order", "topics"],
    "ops": ["schema_version", "order", "entries"],
    "entry": ["group", "levels", "summary", "operation", "inputs", "output", "notes", "examples", "see"],
    "input": ["name", "text", "variadic"],
    "example": ["op", "before", "after", "note"],
    "topic": ["title", "body", "items", "see"],
    "item": ["term", "text"],
}
CHILDREN = {
    "common": {"labels": "texts-by-key", "groups": "texts-by-key", "operands": "texts-by-key",
               "notes": "texts-by-key", "topics": "topics"},
    "ops": {"entries": "entries"},
    "entry": {"summary": "texts", "output": "texts", "inputs": "inputs", "examples": "examples"},
    "input": {"text": "texts"},
    "example": {"note": "texts"},
    "topic": {"title": "texts", "items": "items"},
    "item": {"text": "texts"},
}
FIXED_CHILD = {"entries": "entry", "texts-by-key": "texts", "topics": "topic"}
ITEMS = {"inputs": "input", "examples": "example", "items": "item"}
INLINE_WIDTH = 100


def ordered_keys(value, kind):
    if kind in ORDERS:
        order = ORDERS[kind]
        return [k for k in order if k in value] + sorted(k for k in value if k not in order)
    if kind == "texts":
        return [k for k in LANGUAGE_ORDER if k in value] + sorted(k for k in value if k not in LANGUAGE_ORDER)
    return sorted(value)


def render(value, level, kind):
    """The canonical text of \\p value: stable keys and layout, so a change to
    the data shows as itself in a diff."""
    pad = "  " * level
    inner = pad + "  "
    if isinstance(value, dict):
        if not value:
            return "{}"
        lines = []
        for key in ordered_keys(value, kind):
            child = FIXED_CHILD.get(kind) or CHILDREN.get(kind, {}).get(key, "plain")
            lines.append(f"{inner}{json.dumps(key, ensure_ascii=False)}: {render(value[key], level + 1, child)}")
        return "{\n" + ",\n".join(lines) + "\n" + pad + "}"
    if isinstance(value, list):
        if not value:
            return "[]"
        inline = json.dumps(value, ensure_ascii=False)
        flat = all(not isinstance(item, (dict, list)) or
                   (isinstance(item, list) and all(not isinstance(x, (dict, list)) for x in item))
                   for item in value)
        if flat and len(inline) <= INLINE_WIDTH:
            return inline
        item_kind = ITEMS.get(kind, "texts" if kind == "textlist" else "plain")
        lines = [f"{inner}{render(item, level + 1, item_kind)}" for item in value]
        return "[\n" + ",\n".join(lines) + "\n" + pad + "]"
    return json.dumps(value, ensure_ascii=False)


# A topic's body and an entry's notes are lists of texts, each one in every language.
CHILDREN["topic"]["body"] = "textlist"
CHILDREN["entry"]["notes"] = "textlist"


def dumps(doc, name):
    return render(doc, 0, name) + "\n"


def format_documents(args):
    changed = 0
    for name, doc in load_documents().items():
        path = IR / f"{name}.json"
        text = dumps(doc, name)
        if path.read_text(encoding="utf-8") != text:
            path.write_text(text, encoding="utf-8")
            changed += 1
            print(f"formatted {path.relative_to(REPOSITORY)}")
    print(f"{changed} files rewritten")
    return 0


def write_document(name, doc):
    (IR / f"{name}.json").write_text(dumps(doc, name), encoding="utf-8")


# --------------------------------------------------------------------------
# check
# --------------------------------------------------------------------------

def check_text(report, where, texts, languages, **options):
    isa_help.check_text(report, where, texts, languages, placeholders=("name",), **options)


def is_string_order(order, keys):
    return (isinstance(order, list) and len(order) == len(keys) and
            all(isinstance(item, str) for item in order) and set(order) == set(keys))


def check_see(report, where, see, operations, topics, own):
    if not isinstance(see, list):
        report.error(where, "see must be a list")
        return
    names = []
    for target in see:
        if not isinstance(target, str):
            report.error(where, "see must contain only names")
            continue
        names.append(target)
        if target not in operations and target not in topics:
            report.error(where, f"see {target!r} is neither an operation nor a topic")
        if target == own:
            report.error(where, "an entry cannot refer to itself")
    if len(set(names)) != len(names):
        report.error(where, "see names an entry twice")


def check_common(report, common, languages):
    where = "common.json"
    if common.get("schema_version") != 1:
        report.error(where, "schema_version must be 1")
    if common.get("languages") != languages:
        report.error(where, f"languages must be {languages}")
    for section in ("labels", "groups", "operands", "notes"):
        items = common.get(section)
        if not isinstance(items, dict) or not items:
            report.error(where, f"missing {section}")
            continue
        for key, texts in items.items():
            if not KEY.match(key):
                report.error(f"{where} {section}.{key}", "keys are lower-case letters, digits and '_'")
            check_text(report, f"{where} {section}.{key}", texts, languages,
                       english_only_ok=section == "labels")
    for label in REQUIRED_LABELS:
        if label not in common.get("labels", {}):
            report.error(where, f"labels.{label} is missing")
    groups = set(common.get("groups", {}))
    if not is_string_order(common.get("group_order"), groups):
        report.error(where, "group_order must list every group once")
    topics = common.get("topics")
    if not isinstance(topics, dict) or not topics:
        report.error(where, "missing topics")
        topics = {}
    if not is_string_order(common.get("topic_order"), topics):
        report.error(where, "topic_order must list every topic once")
    return groups, topics


def check_topics(report, topics, operations, languages):
    for key, topic in topics.items():
        at = f"common.json topics.{key}"
        if not KEY.match(key):
            report.error(at, "keys are lower-case letters, digits and '_'")
        if key.upper() in operations:
            report.error(at, "a topic must not share its name with an operation")
        if not isinstance(topic, dict):
            report.error(at, "a topic must be an object")
            continue
        unknown = set(topic) - TOPIC_KEYS
        if unknown:
            report.error(at, f"unknown fields {sorted(unknown)}")
        check_text(report, f"{at} title", topic.get("title"), languages, english_only_ok=True)
        body = topic.get("body")
        if not isinstance(body, list) or not body:
            report.error(at, "body must be a list of paragraphs")
        else:
            for index, paragraph in enumerate(body):
                check_text(report, f"{at} paragraph {index + 1}", paragraph, languages)
        items = topic.get("items", [])
        if not isinstance(items, list):
            report.error(at, "items must be a list")
            items = []
        for index, item in enumerate(items):
            where = f"{at} item {index + 1}"
            if not isinstance(item, dict) or set(item) != {"term", "text"}:
                report.error(where, "an item holds a term and a text")
                continue
            if not isinstance(item["term"], str) or not item["term"].strip():
                report.error(where, "term must be a non-empty string")
            check_text(report, f"{where} text", item["text"], languages)
        check_see(report, at, topic.get("see", []), operations, topics, key)


def shared_text(report, where, value, shared, languages, what, required=True):
    """A text an entry gives in place or by the key of a shared one."""
    if isinstance(value, str):
        if value not in shared:
            report.error(where, f"{what} {value!r} is not in the shared document")
        return
    if value is None:
        if required:
            report.error(where, f"{what} is missing")
        return
    check_text(report, f"{where} {what}", value, languages)


def check_inputs(report, at, entry, operands, languages):
    names = []
    inputs = entry.get("inputs", [])
    if not isinstance(inputs, list):
        report.error(at, "inputs must be a list")
        return names
    for index, item in enumerate(inputs):
        where = f"{at} input {index + 1}"
        if not isinstance(item, dict):
            report.error(where, "an input is an object")
            continue
        unknown = set(item) - INPUT_KEYS
        if unknown:
            report.error(where, f"unknown fields {sorted(unknown)}")
        name = item.get("name")
        if not isinstance(name, str) or not NAME.match(name) or name == "out":
            report.error(where, "name must be a lower-case identifier other than 'out'")
        else:
            names.append(name)
        shared_text(report, where, item.get("text"), operands, languages, "text")
        if item.get("variadic") not in (None, True):
            report.error(where, "variadic may only be true")
        if item.get("variadic") and index != len(inputs) - 1:
            report.error(where, "only the last input can be variadic")
    if len(set(names)) != len(names):
        report.error(at, "an input name is used twice")
    return names


def check_formula(report, at, entry, names):
    operation = entry.get("operation")
    if not isinstance(operation, str) or not operation.strip():
        report.error(at, "operation must be a non-empty formula")
        return
    used = PLACEHOLDER.findall(operation)
    if operation.count("{") != operation.count("}") or "{}" in operation:
        report.error(at, "the formula has unbalanced braces")
    allowed = set(names) | {"out"}
    for placeholder in sorted(set(used) - allowed):
        report.error(at, f"the formula uses {{{placeholder}}}, which is neither an input nor out")
    for name in names:
        if name not in used:
            report.error(at, f"the formula does not show the input {name!r}")
    has_output = entry.get("output") is not None
    if has_output and "out" not in used:
        report.error(at, "the operation has an output but the formula does not show {out}")
    if not has_output and "out" in used:
        report.error(at, "the formula shows {out} but the operation has no output")


def check_entries(report, doc, common, languages, final):
    where = "ops.json"
    if doc.get("schema_version") != 1:
        report.error(where, "schema_version must be 1")
    entries = doc.get("entries")
    if not isinstance(entries, dict):
        report.error(where, "entries must be an object")
        return 0, 0, 0
    groups = set(common.get("groups", {}))
    operands = common.get("operands", {})
    shared_notes = common.get("notes", {})
    topics = common.get("topics", {})
    examples = runnable = 0

    expected = set(engine_opcodes()) | set(EXTRA_OPERATIONS)
    for opcode in sorted(expected - set(entries)):
        report.error(where, f"operation {opcode} has no entry")
    for opcode in sorted(set(entries) - expected):
        report.error(where, f"entry {opcode} is not an operation of NdOps.h")

    order = doc.get("order")
    if not is_string_order(order, entries):
        report.error(where, "order must list every entry once")
        order = []
    group_order = common.get("group_order", [])
    if not isinstance(group_order, list):
        group_order = []
    last = -1
    seen_groups = []
    for opcode in order:
        entry = entries[opcode]
        if not isinstance(entry, dict):
            continue
        group = entry.get("group")
        if group not in group_order:
            continue
        position = group_order.index(group)
        if position < last:
            report.error(where, f"order puts {opcode} in group {group!r} after a later group")
        elif position > last:
            seen_groups.append(group)
        last = max(last, position)
    if len(seen_groups) != len(set(seen_groups)):
        report.error(where, "the entries of a group must follow one another in order")

    for key, entry in entries.items():
        at = f"{where} {key}"
        if not OPCODE.match(key):
            report.error(at, "keys are upper-case opcode names")
        if not isinstance(entry, dict):
            report.error(at, "an operation entry must be an object")
            continue
        unknown = set(entry) - ENTRY_KEYS
        if unknown:
            report.error(at, f"unknown fields {sorted(unknown)}")
        if not isinstance(entry.get("group"), str) or entry["group"] not in groups:
            report.error(at, f"unknown group {entry.get('group')!r}")
        levels = entry.get("levels", list(LEVELS))
        if (not isinstance(levels, list) or not levels or any(level not in LEVELS for level in levels) or
                len(set(levels)) != len(levels) or levels != sorted(levels, key=LEVELS.index)):
            report.error(at, "levels must be a non-empty subset of ['low', 'med'], in that order")
        check_text(report, f"{at} summary", entry.get("summary"), languages)
        names = check_inputs(report, at, entry, operands, languages)
        check_formula(report, at, entry, names)
        if entry.get("output") is not None:
            shared_text(report, at, entry["output"], operands, languages, "output")
        notes = entry.get("notes", [])
        if not isinstance(notes, list):
            report.error(at, "notes must be a list")
            notes = []
        for index, note in enumerate(notes):
            shared_text(report, f"{at} note {index + 1}", note, shared_notes, languages, "note")
        check_see(report, at, entry.get("see", []), entries, topics, key)
        entry_examples = entry.get("examples", [])
        if not isinstance(entry_examples, list):
            report.error(at, "examples must be a list")
            entry_examples = []
        for index, example in enumerate(entry_examples):
            examples += 1
            runnable += check_example(report, f"{at} example {index + 1}", key, entry, example, languages, final)
    return len(entries), examples, runnable


def check_state(report, where, state):
    if not isinstance(state, list):
        report.error(where, "values must be a list of [name, value] pairs")
        return []
    names = []
    for pair in state:
        if (not isinstance(pair, list) or len(pair) != 2 or
                not all(isinstance(item, str) and item for item in pair)):
            report.error(where, f"bad pair {pair!r}")
            continue
        names.append(pair[0])
    if len(set(names)) != len(names):
        report.error(where, "a name is given twice")
    return names


def check_example(report, where, opcode, entry, example, languages, final):
    """Check an example; returns 1 when the evaluator can run it."""
    previous = len(report.errors)
    if not isinstance(example, dict):
        report.error(where, "an example is an object")
        return 0
    unknown = set(example) - EXAMPLE_KEYS
    if unknown:
        report.error(where, f"unknown fields {sorted(unknown)}")
    before = check_state(report, f"{where} before", example.get("before", []))
    after = check_state(report, f"{where} after", example.get("after", [])) if "after" in example else []
    if "note" in example:
        check_text(report, f"{where} note", example["note"], languages, prose_scan=True)
    try:
        parsed = parse_op(example.get("op", ""), opcode)
    except ValueError as error:
        report.error(where, f"op: {error}")
        return 0
    if parsed.opcode not in SEMANTICS:
        report.error(where, f"the evaluator cannot run {parsed.opcode}; give it no example")
        return 0
    inputs = entry.get("inputs", [])
    variadic = bool(inputs) and bool(inputs[-1].get("variadic"))
    fixed = len(inputs) - (1 if variadic else 0)
    if len(parsed.inputs) < fixed or (not variadic and len(parsed.inputs) != fixed):
        report.error(where, f"op has {len(parsed.inputs)} inputs but the entry lists {len(inputs)}")
    if (parsed.output is None) != (entry.get("output") is None):
        report.error(where, "op and entry disagree about the output")
    wanted = reported_names(parsed, before)
    if "after" in example:
        if after != wanted:
            report.error(where, f"after must show {wanted}; run `ir_help.py run --write`")
    elif final:
        report.error(where, "has no recorded result: run `ir_help.py run --write`")
    if len(report.errors) != previous:
        return 0
    try:
        produced = evaluate_parsed(parsed, example.get("before", []))
    except (ValueError, Unsupported) as error:
        report.error(where, str(error))
        return 0
    if "after" in example and example["after"] != produced:
        report.error(where, f"recorded {example['after']} but the run reached {produced}")
    return 1


def check(args):
    report = isa_help.Report()
    languages = isa_help.read_languages(isa_help.ENGINE_LANGUAGES, "NEVERD_HELP_LANGUAGE")
    gui = isa_help.read_languages(isa_help.GUI_LANGUAGES, "NEVERD_LANGUAGE")
    if languages != gui:
        report.error("languages", f"the engine speaks {languages} but the workbench offers {gui}")
    docs = load_documents()
    for name, doc in docs.items():
        if (IR / f"{name}.json").read_text(encoding="utf-8") != dumps(doc, name):
            report.error(f"{name}.json", "is not in canonical form; run `scripts/ir_help.py format`")
    groups, topics = check_common(report, docs["common"], languages)
    entries, examples, runnable = check_entries(report, docs["ops"], docs["common"], languages, args.final)
    check_topics(report, topics, docs["ops"].get("entries", {}), languages)
    for line in report.warnings:
        print("warning:", line, file=sys.stderr)
    if report.errors:
        for line in report.errors[:args.limit]:
            print("error:", line, file=sys.stderr)
        if len(report.errors) > args.limit:
            print(f"error: ... and {len(report.errors) - args.limit} more", file=sys.stderr)
        return 1
    print(f"IR reference: {len(languages)} languages, {entries} operations, {len(topics)} topics, "
          f"{examples} examples ({runnable} runnable)")
    return 0


def stats(args):
    docs = load_documents()
    entries = docs["ops"]["entries"]
    print(f"{'group':12} {'entries':>8} {'examples':>9}")
    for group in docs["common"]["group_order"]:
        members = [e for e in entries.values() if e.get("group") == group]
        print(f"{group:12} {len(members):8} {sum(len(e.get('examples', [])) for e in members):9}")
    print(f"{'total':12} {len(entries):8} {sum(len(e.get('examples', [])) for e in entries.values()):9}")
    return 0


# --------------------------------------------------------------------------
# The evaluator
# --------------------------------------------------------------------------

class Unsupported(Exception):
    """An example the evaluator cannot run."""


class Operand:
    def __init__(self, name, size, constant):
        self.name, self.size, self.constant = name, size, constant
        self.value = int(name, 0) & mask(size) if constant else None


class Parsed:
    def __init__(self, opcode, output, inputs):
        self.opcode, self.output, self.inputs = opcode, output, inputs
        self.names = []  # the names the operation reads, in order of first use
        for operand in inputs:
            if not operand.constant and operand.name not in self.names:
                self.names.append(operand.name)


OP_LINE = re.compile(r"^([A-Z][A-Z0-9_]*)(?: (\S+) =)?((?: \S+)*)$")
TOKEN = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*|0x[0-9A-Fa-f]+|\d+):(\d+)$")


def operand_of(token):
    match = TOKEN.match(token)
    if not match:
        raise ValueError(f"{token!r} is not name:size")
    name, size = match.group(1), int(match.group(2))
    if size < 1 or size > 16:
        raise ValueError(f"{token!r} has an unreasonable size")
    return Operand(name, size, name[0].isdigit())


def parse_op(text, expected=None):
    match = OP_LINE.match(text) if isinstance(text, str) else None
    if not match:
        raise ValueError(f"{text!r} is not OPCODE [out:size =] in:size ...")
    if expected is not None and match.group(1) != expected:
        raise ValueError(f"op is a {match.group(1)}, not a {expected}")
    output = operand_of(match.group(2)) if match.group(2) else None
    if output is not None and output.constant:
        raise ValueError("the output cannot be a constant")
    inputs = [operand_of(token) for token in match.group(3).split()]
    sizes = {}
    for operand in ([output] if output else []) + inputs:
        if operand.constant:
            continue
        if sizes.setdefault(operand.name, operand.size) != operand.size:
            raise ValueError(f"{operand.name} is given two sizes")
    return Parsed(match.group(1), output, inputs)


def mask(size):
    return (1 << (8 * size)) - 1


def signed(value, size):
    value &= mask(size)
    return value - (1 << (8 * size)) if value >> (8 * size - 1) else value


# struct format, stored fraction bits and exponent bias.
FLOAT_FORMATS = {2: ("<e", 10, 15), 4: ("<f", 23, 127), 8: ("<d", 52, 1023)}


def float_format(size):
    if size not in FLOAT_FORMATS:
        raise Unsupported(f"{size}-byte floating point")
    return FLOAT_FORMATS[size]


def float_of(bits, size):
    fmt, _, _ = float_format(size)
    return struct.unpack(fmt, (bits & mask(size)).to_bytes(size, "little"))[0]


def bits_of(value, size):
    """The IEEE bits of \\p value at \\p size bytes, rounded to nearest even;
    a value too large for the format becomes an infinity."""
    fmt, _, _ = float_format(size)
    try:
        return int.from_bytes(struct.pack(fmt, value), "little")
    except OverflowError:
        return int.from_bytes(struct.pack(fmt, math.copysign(math.inf, value)), "little")


def rounded_bits(value, size):
    """Round a finite integer or Fraction directly to the target, ties to even."""
    _, fraction_bits, bias = float_format(size)
    if value == 0:
        return 0
    sign = (value < 0) << (8 * size - 1)
    magnitude = abs(value)
    # Find floor(log2(magnitude)) exactly, including for decimal inputs.
    exponent = magnitude.numerator.bit_length() - magnitude.denominator.bit_length()
    if magnitude < Fraction(2) ** exponent:
        exponent -= 1
    # Subnormals use the spacing of the smallest normal. Fraction.__round__
    # picks the nearest integer without first rounding to a Python float.
    exponent = max(exponent, 1 - bias)
    units = round(magnitude / (Fraction(2) ** (exponent - fraction_bits)))
    # Add, rather than OR, the significand including its leading bit. It
    # supplies one exponent unit for normals, and carries across binades.
    encoded = ((exponent + bias - 1) << fraction_bits) + units
    infinity = (2 * bias + 1) << fraction_bits
    return sign | min(encoded, infinity)


def show_float(value):
    if math.isnan(value):
        return "nan"
    return repr(value)


def parse_float(text, size):
    if text.lower().startswith("0x"):
        return int(text, 0) & mask(size)
    value = float(text)
    # Preserve signed zero and specials. A decimal already outside binary64
    # range cannot be brought back into range by a narrower destination.
    if size == 8 or value == 0 or not math.isfinite(value):
        return bits_of(value, size)
    return rounded_bits(Fraction(text), size)


def divide(x, y):
    """IEEE division: a zero divisor gives an infinity or NaN, not a trap."""
    if y == 0:
        if x == 0 or math.isnan(x):
            return math.nan
        negative = (math.copysign(1.0, x) < 0) != (math.copysign(1.0, y) < 0)
        return -math.inf if negative else math.inf
    return x / y


def square_root(x):
    return math.nan if x < 0 else math.sqrt(x)


def fused_bits(x, y, z, size):
    """x * y + z with one rounding, even when the product alone overflows."""
    if not math.isfinite(x) or not math.isfinite(y):
        return bits_of(x * y + z, size)
    if not math.isfinite(z):
        return bits_of(z, size)
    exact = Fraction(x) * Fraction(y) + Fraction(z)
    if exact == 0:
        # A rational zero has lost its sign (notably -0 * 1 + -0).
        return bits_of(x * y + z, size)
    return rounded_bits(exact, size)


def minimum(x, y):
    if math.isnan(x) or math.isnan(y):
        return math.nan
    if x == 0 and y == 0:
        return -0.0 if math.copysign(1.0, x) < 0 or math.copysign(1.0, y) < 0 else 0.0
    return min(x, y)


def maximum(x, y):
    if math.isnan(x) or math.isnan(y):
        return math.nan
    if x == 0 and y == 0:
        return 0.0 if math.copysign(1.0, x) > 0 or math.copysign(1.0, y) > 0 else -0.0
    return max(x, y)


def with_sign_of(result, x):
    """An integral result of 0 keeps the sign of the value it came from."""
    return math.copysign(0.0, x) if result == 0 else float(result)


def ceiling(x):
    return x if not math.isfinite(x) else with_sign_of(math.ceil(x), x)


def floor_of(x):
    return x if not math.isfinite(x) else with_sign_of(math.floor(x), x)


def round_away(x):
    if not math.isfinite(x):
        return x
    exact = Fraction(x)
    rounded = math.floor(abs(exact) + Fraction(1, 2))
    return with_sign_of(-rounded if exact < 0 else rounded, x)


def round_even(x):
    return x if not math.isfinite(x) else with_sign_of(round(x), x)


def to_integer(x, size, is_signed):
    """A float as an integer of \\p size bytes, the fraction dropped toward zero.
    A value that does not fit saturates, as most architectures do; x86 gives
    its 'integer indefinite' value instead, which no example relies on."""
    if math.isnan(x):
        return 0
    low, high = (-(1 << (8 * size - 1)), (1 << (8 * size - 1)) - 1) if is_signed else (0, mask(size))
    if math.isinf(x):
        return (high if x > 0 else low) & mask(size)
    return max(low, min(high, int(x))) & mask(size)


class Run:
    """The state of one example: named values, memory and the program counter."""

    def __init__(self):
        self.values = {}
        self.sizes = {}
        self.memory = {}
        self.pc = None

    def read_memory(self, address, size):
        data = 0
        for index in range(size):
            if address + index not in self.memory:
                raise ValueError(f"memory at {address + index:#x} is not given in before")
            data |= self.memory[address + index] << (8 * index)
        return data

    def write_memory(self, address, size, data):
        for index in range(size):
            self.memory[address + index] = (data >> (8 * index)) & 0xFF


# What an operation reads and writes: the kind of each input and of the output,
# 'i' for an integer, 'b' for a boolean (zero or one) and 'f' for a float. The
# kind decides how a value is written in an example and how a result is shown.
def kinds(inputs, output):
    return (tuple(inputs), output)


INTEGER_BINARY = kinds("ii", "i")
INTEGER_COMPARE = kinds("ii", "b")
FLOAT_BINARY = kinds("ff", "f")
FLOAT_UNARY = kinds("f", "f")
KINDS = {
    "COPY": kinds("i", "i"), "LOAD": kinds("i", "i"), "STORE": kinds("ii", None),
    "ATOMIC_XCHG": kinds("ii", "i"), "ATOMIC_ADD": kinds("ii", "i"), "ATOMIC_CMPXCHG": kinds("iii", "i"),
    "INT_ZEXT": kinds("i", "i"), "INT_SEXT": kinds("i", "i"), "INT_NEGATE": kinds("i", "i"),
    "INT_NOT": kinds("i", "i"), "INT_NEG2": kinds("i", "i"), "POPCOUNT": kinds("i", "i"),
    "LZCOUNT": kinds("i", "i"), "SUBBYTES": kinds("ii", "i"), "CONCAT": kinds("ii", "i"),
    "INSERT": kinds("iiii", "i"), "EXTRACT": kinds("iii", "i"), "SELECT": kinds("bii", "i"),
    "INT_CARRY": INTEGER_COMPARE, "INT_SOVF": INTEGER_COMPARE, "INT_SBOR": INTEGER_COMPARE,
    "BOOL_AND": kinds("bb", "b"), "BOOL_OR": kinds("bb", "b"), "BOOL_XOR": kinds("bb", "b"),
    "BOOL_NOT": kinds("b", "b"),
    "FLOAT_FMA": kinds("fff", "f"), "FLOAT_ISNAN": kinds("f", "b"),
    "FLOAT_EQUAL": kinds("ff", "b"), "FLOAT_NOTEQUAL": kinds("ff", "b"), "FLOAT_LESS": kinds("ff", "b"),
    "FLOAT_LESSEQUAL": kinds("ff", "b"),
    "FLOAT_INT2FLOAT": kinds("i", "f"), "FLOAT_UINT2FLOAT": kinds("i", "f"),
    "FLOAT_FLOAT2INT": kinds("f", "i"), "FLOAT_FLOAT2UINT": kinds("f", "i"), "FLOAT_TRUNC": kinds("f", "i"),
    "FLOAT_FLOAT2FLOAT": kinds("f", "f"),
    "BRANCH": kinds("i", None), "COND_BR": kinds("ib", None), "INDIR_BR": kinds("i", None),
}
for _name in ("INT_ADD", "INT_SUB", "INT_AND", "INT_OR", "INT_XOR", "INT_LEFT", "INT_RIGHT", "INT_ASHR",
              "INT_MULT", "INT_DIV", "INT_SDIV", "INT_REM", "INT_SREM"):
    KINDS[_name] = INTEGER_BINARY
for _name in ("INT_EQUAL", "INT_NOTEQUAL", "INT_LESS", "INT_SLESS", "INT_LESSEQUAL", "INT_SLESSEQUAL"):
    KINDS[_name] = INTEGER_COMPARE
for _name in ("FLOAT_ADD", "FLOAT_SUB", "FLOAT_MULT", "FLOAT_DIV", "FLOAT_MIN", "FLOAT_MAX", "FLOAT_MINNUM",
              "FLOAT_MAXNUM"):
    KINDS[_name] = FLOAT_BINARY
for _name in ("FLOAT_NEG", "FLOAT_ABS", "FLOAT_SQRT", "FLOAT_CEIL", "FLOAT_FLOOR", "FLOAT_ROUND",
              "FLOAT_ROUNDEVEN"):
    KINDS[_name] = FLOAT_UNARY
CONTROL = ("BRANCH", "COND_BR", "INDIR_BR")
MEMORY_WRITERS = ("STORE", "ATOMIC_XCHG", "ATOMIC_ADD", "ATOMIC_CMPXCHG")
# The operations the evaluator runs; the rest (calls, PHI, INTRINSIC, NOP, CAST) have no example.
SEMANTICS = set(KINDS)


def reported_names(parsed, before):
    """What an example's `after` shows: `pc` for a branch, otherwise the output
    and, for an operation that writes memory, each memory cell `before` names."""
    if parsed.opcode in CONTROL:
        return ["pc"]
    names = [parsed.output.name] if parsed.output else []
    if parsed.opcode in MEMORY_WRITERS:
        names += [name for name in before if name.startswith("[")]
    return names


def execute(opcode, parsed, run):
    """Run one operation; returns the output's bits, or None."""
    inputs = parsed.inputs
    ins = [operand.value if operand.constant else run.values[operand.name] for operand in inputs]
    sizes = [operand.size for operand in inputs]
    out_size = parsed.output.size if parsed.output else 0
    out_mask = mask(out_size) if out_size else 0

    def sgn(index):
        return signed(ins[index], sizes[index])

    def fl(index):
        return float_of(ins[index], sizes[index])

    def boolean(value):
        return 1 if value else 0

    a = ins[0] if ins else 0
    b = ins[1] if len(ins) > 1 else 0

    if opcode == "COPY" or opcode == "INT_ZEXT":
        return a & out_mask
    if opcode == "INT_SEXT":
        return signed(a, sizes[0]) & out_mask
    if opcode in ("INT_NEGATE", "INT_NOT"):
        return ~a & out_mask
    if opcode == "INT_NEG2":
        return -a & out_mask
    if opcode == "INT_ADD":
        return (a + b) & out_mask
    if opcode == "INT_SUB":
        return (a - b) & out_mask
    if opcode == "INT_MULT":
        return (a * b) & out_mask
    if opcode == "INT_AND":
        return a & b & out_mask
    if opcode == "INT_OR":
        return (a | b) & out_mask
    if opcode == "INT_XOR":
        return (a ^ b) & out_mask
    if opcode == "INT_LEFT":
        return ((a << b) & mask(sizes[0]) if b < 8 * sizes[0] else 0) & out_mask
    if opcode == "INT_RIGHT":
        return (a >> b if b < 8 * sizes[0] else 0) & out_mask
    if opcode == "INT_ASHR":
        return ((sgn(0) >> min(b, 8 * sizes[0] - 1)) & mask(sizes[0])) & out_mask
    if opcode in ("INT_DIV", "INT_REM"):
        if b == 0:
            raise ValueError("the divisor is zero")
        return (a // b if opcode == "INT_DIV" else a % b) & out_mask
    if opcode in ("INT_SDIV", "INT_SREM"):
        x, y = sgn(0), sgn(1)
        if y == 0:
            raise ValueError("the divisor is zero")
        if x == -(1 << (8 * sizes[0] - 1)) and y == -1:
            raise ValueError("the quotient does not fit")
        quotient = abs(x) // abs(y)
        quotient = -quotient if (x < 0) != (y < 0) else quotient
        remainder = x - quotient * y
        return (quotient if opcode == "INT_SDIV" else remainder) & out_mask
    if opcode == "INT_EQUAL":
        return boolean(a == b)
    if opcode == "INT_NOTEQUAL":
        return boolean(a != b)
    if opcode == "INT_LESS":
        return boolean(a < b)
    if opcode == "INT_SLESS":
        return boolean(sgn(0) < sgn(1))
    if opcode == "INT_LESSEQUAL":
        return boolean(a <= b)
    if opcode == "INT_SLESSEQUAL":
        return boolean(sgn(0) <= sgn(1))
    if opcode == "INT_CARRY":
        return boolean((a + b) >> (8 * sizes[0]))
    if opcode == "INT_SOVF":
        total = sgn(0) + sgn(1)
        return boolean(total != signed(total, sizes[0]))
    if opcode == "INT_SBOR":
        difference = sgn(0) - sgn(1)
        return boolean(difference != signed(difference, sizes[0]))
    if opcode == "BOOL_AND":
        return boolean(a and b)
    if opcode == "BOOL_OR":
        return boolean(a or b)
    if opcode == "BOOL_XOR":
        return boolean(bool(a) != bool(b))
    if opcode == "BOOL_NOT":
        return boolean(not a)
    if opcode == "POPCOUNT":
        return bin(a & mask(sizes[0])).count("1") & out_mask
    if opcode == "LZCOUNT":
        return (8 * sizes[0] - (a & mask(sizes[0])).bit_length()) & out_mask
    if opcode == "CONCAT":
        return ((a << (8 * sizes[1])) | b) & out_mask
    if opcode == "SUBBYTES":
        if b + out_size > sizes[0]:
            raise ValueError("SUBBYTES reads past the end of the input")
        return (a >> (8 * b)) & out_mask
    if opcode == "INSERT":
        position, length = ins[2], ins[3]
        field = (1 << length) - 1
        return ((a & ~(field << position)) | ((b & field) << position)) & out_mask
    if opcode == "EXTRACT":
        position, length = ins[1], ins[2]
        return (a >> position) & ((1 << length) - 1) & out_mask
    if opcode == "SELECT":
        return (ins[1] if a else ins[2]) & out_mask

    if opcode == "LOAD":
        return run.read_memory(a, out_size)
    if opcode == "STORE":
        run.write_memory(a, sizes[1], b)
        return None
    if opcode in ("ATOMIC_XCHG", "ATOMIC_ADD", "ATOMIC_CMPXCHG"):
        old = run.read_memory(a, out_size)
        if opcode == "ATOMIC_XCHG":
            run.write_memory(a, out_size, b)
        elif opcode == "ATOMIC_ADD":
            run.write_memory(a, out_size, (old + b) & out_mask)
        elif old == b:
            run.write_memory(a, out_size, ins[2])
        return old

    if opcode == "BRANCH" or opcode == "INDIR_BR":
        run.pc = a
        return None
    if opcode == "COND_BR":
        if b:
            run.pc = a
        return None

    # Floating point.
    if opcode in ("FLOAT_ADD", "FLOAT_SUB", "FLOAT_MULT", "FLOAT_DIV"):
        x, y = fl(0), fl(1)
        result = {"FLOAT_ADD": x + y, "FLOAT_SUB": x - y, "FLOAT_MULT": x * y}.get(opcode)
        return bits_of(divide(x, y) if result is None else result, out_size)
    if opcode == "FLOAT_FMA":
        return fused_bits(fl(0), fl(1), fl(2), out_size)
    if opcode == "FLOAT_NEG":
        return a ^ (1 << (8 * sizes[0] - 1))
    if opcode == "FLOAT_ABS":
        return a & (mask(sizes[0]) >> 1)
    if opcode == "FLOAT_SQRT":
        return bits_of(square_root(fl(0)), out_size)
    if opcode in ("FLOAT_CEIL", "FLOAT_FLOOR", "FLOAT_ROUND", "FLOAT_ROUNDEVEN"):
        rounder = {"FLOAT_CEIL": ceiling, "FLOAT_FLOOR": floor_of, "FLOAT_ROUND": round_away,
                   "FLOAT_ROUNDEVEN": round_even}[opcode]
        return bits_of(rounder(fl(0)), out_size)
    if opcode in ("FLOAT_MIN", "FLOAT_MAX"):
        return bits_of((minimum if opcode == "FLOAT_MIN" else maximum)(fl(0), fl(1)), out_size)
    if opcode in ("FLOAT_MINNUM", "FLOAT_MAXNUM"):
        x, y = fl(0), fl(1)
        if math.isnan(x):
            return bits_of(y, out_size)
        if math.isnan(y):
            return bits_of(x, out_size)
        return bits_of((minimum if opcode == "FLOAT_MINNUM" else maximum)(x, y), out_size)
    if opcode == "FLOAT_EQUAL":
        return boolean(fl(0) == fl(1))
    if opcode == "FLOAT_NOTEQUAL":
        return boolean(not fl(0) == fl(1))
    if opcode == "FLOAT_LESS":
        return boolean(fl(0) < fl(1))
    if opcode == "FLOAT_LESSEQUAL":
        return boolean(fl(0) <= fl(1))
    if opcode == "FLOAT_ISNAN":
        return boolean(math.isnan(fl(0)))
    if opcode == "FLOAT_INT2FLOAT":
        return rounded_bits(sgn(0), out_size)
    if opcode == "FLOAT_UINT2FLOAT":
        return rounded_bits(a, out_size)
    if opcode in ("FLOAT_FLOAT2INT", "FLOAT_TRUNC"):
        return to_integer(fl(0), out_size, True)
    if opcode == "FLOAT_FLOAT2UINT":
        return to_integer(fl(0), out_size, False)
    if opcode == "FLOAT_FLOAT2FLOAT":
        return bits_of(fl(0), out_size)
    raise Unsupported(opcode)


def check_signature(parsed):
    """Check the example evaluator's domain, not the shapes of every ISA."""
    op = parsed.opcode
    if op not in SEMANTICS:
        raise Unsupported(op)
    inputs, output = KINDS[op]
    if len(parsed.inputs) != len(inputs):
        raise ValueError(f"{op} takes {len(inputs)} inputs, not {len(parsed.inputs)}")
    if (parsed.output is None) != (output is None):
        raise ValueError(f"{op} has the wrong number of outputs")
    if "pc" in parsed.names or (parsed.output and parsed.output.name == "pc"):
        raise ValueError("pc is reserved for the program counter of a branch")
    widths = [operand.size for operand in parsed.inputs]
    out = parsed.output.size if parsed.output else 0
    if output == "b" and out != 1:
        raise ValueError(f"{op} needs a one-byte flag output")
    if op in ("INT_ZEXT", "INT_SEXT") and widths[0] >= out:
        raise ValueError(f"{op} must widen its input")
    if op == "CONCAT" and sum(widths) != out:
        raise ValueError("CONCAT output must hold exactly both inputs")
    if op in ("INT_DIV", "INT_SDIV", "INT_REM", "INT_SREM", "FLOAT_FMA") and any(w != out for w in widths):
        raise ValueError(f"{op} needs equal input and output widths")
    if op in ("INT_CARRY", "INT_SOVF", "INT_SBOR", "FLOAT_EQUAL", "FLOAT_NOTEQUAL", "FLOAT_LESS",
              "FLOAT_LESSEQUAL") and widths[0] != widths[1]:
        raise ValueError(f"{op} needs equal input widths")
    return inputs, output


def evaluate(example, opcode=None):
    """Run \\p example; returns the [name, value] pairs its `after` shows."""
    if not isinstance(example, dict):
        raise ValueError("an example is an object")
    before = example.get("before", [])
    report = isa_help.Report()
    check_state(report, "before", before)
    if report.errors:
        raise ValueError("; ".join(report.errors))
    return evaluate_parsed(parse_op(example.get("op", ""), opcode), before)


def evaluate_parsed(parsed, before):
    input_kinds, output_kind = check_signature(parsed)
    run = Run()
    kind_of = {}
    for operand, kind in zip(parsed.inputs, input_kinds):
        if not operand.constant:
            kind_of.setdefault(operand.name, kind)
            run.sizes[operand.name] = operand.size
    for name, text in before:
        if name.startswith("["):
            shown, width = isa_help.parse_name(name)
            if width is None:
                raise ValueError(f"{name} needs a width")
            run.write_memory(isa_help.split_memory(shown), width, isa_help.parse_value(text))
        elif name == "pc":
            run.pc = isa_help.parse_value(text)
        else:
            if name not in run.sizes:
                raise ValueError(f"before gives {name!r}, which the operation does not read")
            size = run.sizes[name]
            if kind_of[name] == "f":
                run.values[name] = parse_float(text, size)
            else:
                run.values[name] = isa_help.parse_value(text) & mask(size)
    for name in parsed.names:
        if name not in run.values:
            raise ValueError(f"before gives no value for {name!r}")
    result = execute(parsed.opcode, parsed, run)
    if parsed.output is not None:
        run.values[parsed.output.name] = result
    shown = []
    for name in reported_names(parsed, [n for n, _ in before]):
        if name.startswith("["):
            address, width = isa_help.parse_name(name)
            shown.append([name, f"{run.read_memory(isa_help.split_memory(address), width):#x}"])
        elif name == "pc":
            if run.pc is None:
                raise ValueError("before gives no fallthrough pc")
            shown.append([name, f"{run.pc:#x}"])
        else:
            bits = run.values[name]
            if output_kind == "f":
                shown.append([name, show_float(float_of(bits, parsed.output.size))])
            elif output_kind == "b":
                shown.append([name, str(bits)])
            else:
                shown.append([name, f"{bits:#x}"])
    return shown


def run_examples(args):
    docs = load_documents()
    entries = docs["ops"]["entries"]
    unknown = set(args.entry or []) - entries.keys()
    if unknown:
        print(f"error: unknown entries {sorted(unknown)}", file=sys.stderr)
        return 1
    updates = []
    failures = changed = executed = skipped = 0
    for key, entry in entries.items():
        if args.entry and key not in args.entry:
            continue
        for index, example in enumerate(entry.get("examples", [])):
            where = f"{key} example {index + 1}"
            try:
                produced = evaluate(example, key)
            except Unsupported as error:
                print(f"skipped {where}: {error}", file=sys.stderr)
                skipped += 1
                continue
            except Exception as error:  # noqa: BLE001 - report which example broke
                print(f"error: {where}: {type(error).__name__}: {error}", file=sys.stderr)
                failures += 1
                continue
            executed += 1
            if example.get("after") != produced:
                if args.write:
                    updates.append((example, produced))
                else:
                    print(f"error: {where}: recorded {example.get('after')} but the run reached {produced}",
                          file=sys.stderr)
                    failures += 1
    # Never publish a partial set of new answers when a selected row failed.
    if args.write and not (failures or skipped):
        for example, produced in updates:
            example["after"] = produced
        changed = len(updates)
        write_document("ops", docs["ops"])
    print(f"ran {executed} examples, {changed} recorded, {skipped} skipped, {failures} failed")
    return 1 if failures or skipped else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command")
    p = sub.add_parser("check", help="validate the reference")
    p.add_argument("--final", action="store_true", help="also require a recorded result for every example")
    p.add_argument("--limit", type=int, default=60, help="errors to print")
    p.set_defaults(handler=check)
    p = sub.add_parser("run", help="execute the examples")
    p.add_argument("--entry", action="append", help="only this operation")
    p.add_argument("--write", action="store_true", help="record the values each run reached")
    p.set_defaults(handler=run_examples)
    p = sub.add_parser("stats", help="count entries and examples")
    p.set_defaults(handler=stats)
    p = sub.add_parser("format", help="rewrite the documents in canonical form")
    p.set_defaults(handler=format_documents)
    args = parser.parse_args()
    if not args.command:
        args = parser.parse_args(["check"])
    return args.handler(args)


if __name__ == "__main__":
    sys.exit(main())
