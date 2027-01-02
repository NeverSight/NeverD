#!/usr/bin/env python3
"""Validate and run the instruction reference behind `neverd isa`.

`resources/isa/` holds the reference the engine embeds: `common.json` (the
shared labels, groups and spelling notes) and one file per instruction-set
family. Every text in it exists in each interface language, written ahead of
time; nothing is generated when a reader asks. This tool keeps that data
honest.

  check     Validate the schema, the languages, aliases, notes, placeholders
            and cross references, and for the EVM, SBF, bytecode, AVR, M68000,
            SPARC, Xtensa and Cell SPU families, that every opcode has an entry.
  run       Execute each example (assemble it, run it in an emulator, or in a
            small reference evaluator for the EVM, SBF, bytecode, AVR, M68000,
            SPARC, Xtensa and Cell SPU families)
            and compare the
            machine state it reaches with the `after` the entry shows;
            `--write` records what the run produced.
  stats     Count the entries, aliases and examples of each family.
  format    Rewrite the documents in their canonical layout.

The emulators are optional (`pip install keystone-engine unicorn`, and
llvm-mc for RISC-V); `check` needs none of them.
"""
from __future__ import annotations

import argparse
import json
import platform
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

REPOSITORY = Path(__file__).resolve().parents[1]
ISA = REPOSITORY / "resources" / "isa"
ENGINE_LANGUAGES = REPOSITORY / "lib" / "sdk" / "capi" / "InstructionHelpLanguages.def"
GUI_LANGUAGES = REPOSITORY / "tools" / "neverd-gui" / "app" / "Languages.def"
EVM_OPCODES = REPOSITORY / "include" / "neverd" / "evm" / "bytecode" / "EVMOpcodes.def"
SBF_OPCODES = REPOSITORY / "include" / "neverd" / "sbf" / "runtime" / "SBFOpcodes.def"

FAMILIES = ("x86", "arm64", "arm", "mips", "riscv", "ppc", "evm", "sbf",
            "jvm", "dex", "python", "lua", "luajit", "luau", "luastack",
            "wasm", "cil", "avr", "m68k", "sparc", "xtensa", "spu")
ENTRY_KEYS = {"group", "summary", "operation", "forms", "flags", "tips", "examples", "see", "kind"}
EXAMPLE_KEYS = {"asm", "before", "after", "report", "note", "mode", "stop"}
FLAG_KEYS = ("writes", "reads", "undefined")
MAX_ALIAS_HOPS = 4
KEY = re.compile(r"^[a-z0-9_./{}+-]+$")
# Words an English text carries that a translation must keep as they are:
# registers, flags, numbers, mixed letters and digits (x86, SHA3, 0x80).
LITERAL = re.compile(r"0x[0-9A-Fa-f]+|[A-Za-z_]*[A-Za-z][A-Za-z_]*\d[A-Za-z0-9_]*|\b[A-Z]{2,}[A-Z0-9_]*\b|\d+")
# Capitalised English words that name an operation and are translated.
TRANSLATED_WORDS = {"AND", "OR", "NOT", "XOR", "NAND", "NOR", "MOD", "NOP", "CPU", "ID"}
SCRIPTS = {
    "zh-CN": re.compile(r"[\u4e00-\u9fff]"),
    "zh-TW": re.compile(r"[\u4e00-\u9fff]"),
    "ja": re.compile(r"[\u3040-\u30ff\u4e00-\u9fff]"),
    "ko": re.compile(r"[\uac00-\ud7af]"),
    "ru": re.compile(r"[\u0400-\u04ff]"),
    "ar": re.compile(r"[\u0600-\u06ff]"),
}
LATIN = ("fr", "de", "es", "it")
# Three or more lower-case English words in a row. The result expression of an example is one string shared by
# every language, so a sentence of English written into it stays English in the Chinese or Russian note.
ENGLISH_RUN = re.compile(r"(?<![\w.\[\]#$%@])[a-z]{2,}(?: [a-z]{2,}){2,}(?![\w\[\]])")


def read_languages(path, macro):
    return re.findall(rf'{macro}\("([^"]+)"', path.read_text(encoding="utf-8"))


def load_documents():
    docs = {}
    for name in ("common", *FAMILIES):
        path = ISA / f"{name}.json"
        docs[name] = json.loads(path.read_text(encoding="utf-8"))
    return docs


# --------------------------------------------------------------------------
# format
# --------------------------------------------------------------------------

LANGUAGE_ORDER = read_languages(ENGINE_LANGUAGES, "NEVERD_HELP_LANGUAGE")
ORDERS = {
    "doc": ["schema_version", "family", "languages", "labels", "groups", "modifiers", "entries"],
    "entry": ["alias", "kind", "group", "summary", "operation", "forms", "flags", "tips", "examples", "see"],
    "example": ["asm", "mode", "before", "report", "stop", "after", "note"],
    "flags": ["writes", "reads", "undefined"],
}
SORTED_KINDS = ("entries", "texts-by-key")
CHILDREN = {
    "doc": {"entries": "entries", "labels": "texts-by-key", "groups": "texts-by-key",
            "modifiers": "texts-by-key"},
    "entry": {"summary": "texts", "tips": "tips", "examples": "examples", "flags": "flags"},
    "example": {"note": "texts", "before": "state", "after": "state"},
}
FIXED_CHILD = {"entries": "entry", "texts-by-key": "texts"}
ITEMS = {"tips": "texts", "examples": "example"}
INLINE_WIDTH = 100


def ordered_keys(value, kind):
    if kind in ORDERS:
        order = ORDERS[kind]
        return [k for k in order if k in value] + sorted(k for k in value if k not in order)
    if kind == "texts":
        return [k for k in LANGUAGE_ORDER if k in value] + sorted(k for k in value if k not in LANGUAGE_ORDER)
    return sorted(value)


def render(value, level, kind):
    """The canonical text of \p value: stable keys and layout, so a change to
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
        item_kind = ITEMS.get(kind, "plain")
        lines = [f"{inner}{render(item, level + 1, item_kind)}" for item in value]
        return "[\n" + ",\n".join(lines) + "\n" + pad + "]"
    return json.dumps(value, ensure_ascii=False)


def dumps(doc):
    return render(doc, 0, "doc") + "\n"


def format_documents(args):
    changed = 0
    for name, doc in load_documents().items():
        path = ISA / f"{name}.json"
        text = dumps(doc)
        if path.read_text(encoding="utf-8") != text:
            path.write_text(text, encoding="utf-8")
            changed += 1
            print(f"formatted {path.relative_to(REPOSITORY)}")
    print(f"{changed} files rewritten")
    return 0


# --------------------------------------------------------------------------
# check
# --------------------------------------------------------------------------

class Report:
    def __init__(self):
        self.errors = []
        self.warnings = []

    def error(self, where, text):
        self.errors.append(f"{where}: {text}")

    def warn(self, where, text):
        self.warnings.append(f"{where}: {text}")


PLACEHOLDERS = ("n", "target", "mnemonic", "family", "architecture")


def check_text(report, where, texts, languages, english_only_ok=False, prose_scan=False,
               placeholders=PLACEHOLDERS):
    """One text in every language, each in its own script, keeping the
    literals of the English. With \p prose_scan a text in a language that is
    not written in Latin letters must not carry English sentences either.
    \p placeholders are the `{names}` a text may hold."""
    if not isinstance(texts, dict):
        report.error(where, "a text must map language codes to strings")
        return
    missing = [code for code in languages if code not in texts]
    extra = [code for code in texts if code not in languages]
    if missing:
        report.error(where, f"missing languages {missing}")
    if extra:
        report.error(where, f"unknown languages {extra}")
    english = texts.get("en", "")
    for code in languages:
        text = texts.get(code)
        if text is None:
            continue
        if not isinstance(text, str) or not text.strip():
            report.error(where, f"{code}: empty text")
            continue
        if text != text.strip() or "\n" in text:
            report.error(where, f"{code}: text has stray whitespace")
        if text.count("{") != text.count("}"):
            report.error(where, f"{code}: unbalanced braces")
        for placeholder in re.findall(r"\{([^}]*)\}", text):
            if placeholder not in placeholders:
                report.error(where, f"{code}: unknown placeholder {{{placeholder}}}")
        if code == "en":
            if re.search(r"[^\x00-\x7f\u00b7\u2014\u2013\u2192\u2190\u2026\u2018\u2019\u201c\u201d\u00d7\u2260\u2264\u2265\u2212\u00f7]", text):
                report.warn(where, "en: non-ASCII characters")
            continue
        script = SCRIPTS.get(code)
        if script and not script.search(text):
            report.error(where, f"{code}: no {code} script in {text[:40]!r}")
        if script and prose_scan:
            run = ENGLISH_RUN.search(text)
            if run:
                report.error(where, f"{code}: English words {run.group(0)!r} in the text; the result "
                                    "expression is shared by all languages, so write it in symbols")
        if code in LATIN and (SCRIPTS["ru"].search(text) or SCRIPTS["zh-CN"].search(text)):
            report.error(where, f"{code}: wrong script in {text[:40]!r}")
        if text == english and not english_only_ok:
            report.error(where, f"{code}: identical to the English text")
        for literal in set(LITERAL.findall(english)) - TRANSLATED_WORDS:
            if literal not in text:
                report.error(where, f"{code}: lost {literal!r} of the English text")
        for placeholder in set(re.findall(r"\{[^}]*\}", english)):
            if placeholder not in text:
                report.error(where, f"{code}: lost placeholder {placeholder}")


def check_common(report, common, languages):
    where = "common.json"
    if common.get("schema_version") != 1:
        report.error(where, "schema_version must be 1")
    if common.get("languages") != languages:
        report.error(where, f"languages must be {languages}")
    for section in ("labels", "groups", "modifiers"):
        items = common.get(section)
        if not isinstance(items, dict) or not items:
            report.error(where, f"missing {section}")
            continue
        for key, texts in items.items():
            check_text(report, f"{where} {section}.{key}", texts, languages, english_only_ok=True)
    return set(common.get("groups", {})), set(common.get("modifiers", {}))


def alias_target(entries, key):
    """The entry an alias chain reaches, or None for a broken chain."""
    entry = entries.get(key)
    for _ in range(MAX_ALIAS_HOPS + 1):
        if entry is None:
            return None
        if "alias" not in entry:
            return entry
        entry = entries.get(entry["alias"])
    return None


# The engine explains the trailing dot of a PowerPC mnemonic from the entry's group
# (`noteFor` in InstructionHelp.cpp): CR1 for float, CR6 for simd, CR0 for any other group.
PPC_RECORD_FIELD = {"float": "CR1", "simd": "CR6"}
RECORD_WRITE = re.compile(r"^(CR[016])\b")


def check_ppc_record(report, where, entries):
    """An entry whose dot records elsewhere than its group's note claims lists its dotted spellings.

    `vstribl.` records in CR6 although the group `string` gets the CR0 note, so the entry holds an
    alias row for each dotted spelling: an exact spelling is explained by the entry's own text and
    gets no generic note.
    """
    for key, entry in entries.items():
        if "alias" in entry or key.endswith("."):
            continue
        writes = entry.get("flags", {}).get("writes", [])
        recorded = {m.group(1) for item in writes if isinstance(item, str) and (m := RECORD_WRITE.match(item))}
        expected = PPC_RECORD_FIELD.get(entry.get("group"), "CR0")
        if not recorded or expected in recorded:
            continue
        spellings = {form.split()[0] for form in entry.get("forms", []) if form.split()}
        missing = sorted({s if s.endswith(".") else s + "." for s in spellings} - set(entries))
        if missing:
            report.error(f"{where} {key}",
                         f"it writes {sorted(recorded)} but the engine's dot note for group "
                         f"{entry.get('group')!r} says {expected}; add alias rows for {missing} "
                         f"or move the entry to the group that matches")


def check_state(report, where, state):
    if not isinstance(state, list):
        report.error(where, "machine state must be a list of [name, value] pairs")
        return []
    names = []
    for pair in state:
        if (not isinstance(pair, list) or len(pair) != 2 or
                not all(isinstance(item, str) and item for item in pair)):
            report.error(where, f"bad state pair {pair!r}")
            continue
        names.append(pair[0])
    if len(set(names)) != len(names):
        report.error(where, "a name is given twice")
    return names


def check_family(report, name, doc, groups, modifiers, languages, final):
    where = f"{name}.json"
    if doc.get("schema_version") != 1:
        report.error(where, "schema_version must be 1")
    if doc.get("family") != name:
        report.error(where, f"family must be {name!r}")
    entries = doc.get("entries")
    if not isinstance(entries, dict):
        report.error(where, "entries must be an object")
        return 0, 0, 0
    aliases = canonical = examples = 0
    for key, entry in entries.items():
        at = f"{where} {key}"
        if not KEY.match(key):
            report.error(at, "keys are lower-case letters, digits, '_', '.', '-', '/' and '+'")
        if "alias" in entry:
            aliases += 1
            if set(entry) != {"alias"}:
                report.error(at, "an alias holds nothing but its target")
            if alias_target(entries, key) is None:
                report.error(at, f"alias chain through {entry['alias']!r} does not end in an entry")
            continue
        canonical += 1
        unknown = set(entry) - ENTRY_KEYS
        if unknown:
            report.error(at, f"unknown fields {sorted(unknown)}")
        if entry.get("group") not in groups:
            report.error(at, f"unknown group {entry.get('group')!r}")
        if entry.get("kind") not in (None, "prefix"):
            report.error(at, "kind may only be 'prefix'")
        check_text(report, f"{at} summary", entry.get("summary"), languages)
        if "operation" in entry and not isinstance(entry["operation"], str):
            report.error(at, "operation must be a string")
        forms = entry.get("forms", [])
        if not isinstance(forms, list) or not all(isinstance(f, str) and f for f in forms):
            report.error(at, "forms must be a list of strings")
        flags = entry.get("flags", {})
        if not isinstance(flags, dict) or set(flags) - set(FLAG_KEYS):
            report.error(at, "flags may hold writes, reads and undefined")
        else:
            for kind, names in flags.items():
                if (not isinstance(names, list) or not names or len(set(names)) != len(names) or
                        not all(isinstance(n, str) and n for n in names)):
                    report.error(at, f"flags.{kind} must be a list of distinct names")
        for index, tip in enumerate(entry.get("tips", [])):
            check_text(report, f"{at} tip {index + 1}", tip, languages)
        for index, see in enumerate(entry.get("see", [])):
            if see not in entries:
                report.error(at, f"see {see!r} is not an entry of {name}")
            if see == key:
                report.error(at, "an entry cannot refer to itself")
        for index, example in enumerate(entry.get("examples", [])):
            examples += 1
            check_example(report, f"{at} example {index + 1}", example, languages, final)
    for key in entries:
        entry = entries[key]
        if "alias" in entry and not isinstance(entry["alias"], str):
            report.error(f"{where} {key}", "alias must name an entry")
    if name == "ppc":
        check_ppc_record(report, where, entries)
    return canonical, aliases, examples


def check_example(report, where, example, languages, final):
    if not isinstance(example, dict):
        report.error(where, "an example is an object")
        return
    unknown = set(example) - EXAMPLE_KEYS
    if unknown:
        report.error(where, f"unknown fields {sorted(unknown)}")
    if not isinstance(example.get("asm"), str) or not example["asm"].strip():
        report.error(where, "asm must be a non-empty string")
    before = check_state(report, f"{where} before", example.get("before", []))
    after = check_state(report, f"{where} after", example.get("after", [])) if "after" in example else []
    reported = example.get("report")
    if reported is not None:
        if not isinstance(reported, list) or not all(isinstance(n, str) for n in reported):
            report.error(where, "report must be a list of names")
        elif final and "after" not in example:
            report.error(where, "has a report but no recorded result: run `isa_help.py run --write`")
        elif after and [n.split(":")[0] for n in reported] != after:
            report.error(where, "after does not follow report; run `isa_help.py run --write`")
    elif "after" in example:
        report.error(where, "after without a report to reproduce it")
    if "note" in example:
        check_text(report, f"{where} note", example["note"], languages, prose_scan=True)


def check_complete(report, docs):
    """Every EVM opcode and SBF instruction the engine defines has an entry."""
    evm = docs["evm"]["entries"]
    text = EVM_OPCODES.read_text(encoding="utf-8")
    for name in re.findall(r"^EVM_OPCODE\((\w+),", text, re.M):
        key = re.sub(r"^(push|dup|swap|log)\d+$", r"\1", name.lower())
        if key not in evm:
            report.error("evm.json", f"opcode {name} has no entry '{key}'")
    for name in re.findall(r"^EVM_OPCODE_NAME_ALIAS\(\w+,\s*(\w+),", text, re.M):
        if name.lower() not in evm:
            report.error("evm.json", f"opcode alias {name} has no entry")
    sbf = docs["sbf"]["entries"]
    text = SBF_OPCODES.read_text(encoding="utf-8")
    for mnemonic in sorted(set(re.findall(r'^SBF_OPCODE\(\w+,\s*0x[0-9a-fA-F]+,\s*"(\w+)"', text, re.M))):
        if mnemonic not in sbf:
            report.error("sbf.json", f"instruction {mnemonic} has no entry")
    try:
        from isa_help_bytecode import INVENTORIES, entry_key
    except ImportError:
        from scripts.isa_help_bytecode import INVENTORIES, entry_key
    for family, inventory in INVENTORIES.items():
        entries = docs[family]["entries"]
        for mnemonic in inventory():
            key = entry_key(family, mnemonic)
            if key not in entries:
                report.error(f"{family}.json", f"instruction {mnemonic} has no entry '{key}'")
    try:
        from isa_help_cpu import INVENTORIES as CPU_INVENTORIES
    except ImportError:
        from scripts.isa_help_cpu import INVENTORIES as CPU_INVENTORIES
    for family, inventory in CPU_INVENTORIES.items():
        entries = docs[family]["entries"]
        for mnemonic in inventory:
            if mnemonic not in entries:
                report.error(f"{family}.json", f"instruction {mnemonic} has no entry")


def check(args):
    report = Report()
    languages = read_languages(ENGINE_LANGUAGES, "NEVERD_HELP_LANGUAGE")
    gui = read_languages(GUI_LANGUAGES, "NEVERD_LANGUAGE")
    if languages != gui:
        report.error("languages", f"the engine speaks {languages} but the workbench offers {gui}")
    docs = load_documents()
    for name, doc in docs.items():
        if (ISA / f"{name}.json").read_text(encoding="utf-8") != dumps(doc):
            report.error(f"{name}.json", "is not in canonical form; run `scripts/isa_help.py format`")
    groups, modifiers = check_common(report, docs["common"], languages)
    totals = {}
    for name in FAMILIES:
        totals[name] = check_family(report, name, docs[name], groups, modifiers, languages, args.final)
    if args.complete or args.final:
        check_complete(report, docs)
    for line in report.warnings:
        print("warning:", line, file=sys.stderr)
    if report.errors:
        for line in report.errors[:args.limit]:
            print("error:", line, file=sys.stderr)
        if len(report.errors) > args.limit:
            print(f"error: ... and {len(report.errors) - args.limit} more", file=sys.stderr)
        return 1
    entries = sum(t[0] for t in totals.values())
    aliases = sum(t[1] for t in totals.values())
    examples = sum(t[2] for t in totals.values())
    print(f"instruction reference: {len(languages)} languages, {len(FAMILIES)} families, "
          f"{entries} entries, {aliases} aliases, {examples} examples")
    return 0


def stats(args):
    docs = load_documents()
    print(f"{'family':8} {'entries':>8} {'aliases':>8} {'examples':>9} {'run':>5}")
    for name in FAMILIES:
        entries = docs[name]["entries"]
        canonical = [e for e in entries.values() if "alias" not in e]
        examples = [x for e in canonical for x in e.get("examples", [])]
        run = [x for x in examples if "report" in x]
        print(f"{name:8} {len(canonical):8} {len(entries) - len(canonical):8} {len(examples):9} {len(run):5}")
    return 0


# --------------------------------------------------------------------------
# run
# --------------------------------------------------------------------------

class Unavailable(Exception):
    """A tool the family's examples need is not installed."""


def parse_value(text):
    return int(text, 0)


def parse_name(name):
    """`[0x1000]:4` is four bytes at 0x1000; the name shown drops the width."""
    if name.startswith("["):
        shown, _, width = name.partition(":")
        return shown, int(width) if width else None
    return name, None


def split_memory(name):
    address = parse_value(name[1:-1])
    return address


class Runner:
    family = ""
    pad = {}  # register name prefix -> hex digits a vector register is padded to
    memory_width = 8

    def format(self, name, value):
        if name.startswith("["):
            raise AssertionError("memory is formatted by the caller")
        for prefix, digits in self.pad.items():
            if name.startswith(prefix):
                return f"0x{value:0{digits}x}"
        if name.isupper() and len(name) <= 3 and name in self.flag_names():
            return str(value)
        return f"0x{value:x}"

    def flag_names(self):
        return ()

    def run(self, example):
        raise NotImplementedError


class UnicornRunner(Runner):
    """Assemble with Keystone (or llvm-mc), run in Unicorn."""
    CODE = 0x401000
    CODE_SIZE = 0x10000
    DATA = 0x1000
    DATA_SIZE = 0x10000
    STACK = 0x8000
    endian = "little"

    def modules(self):
        try:
            import keystone
            import unicorn
        except ImportError as error:
            raise Unavailable(f"{error.name} is not installed") from error
        return keystone, unicorn

    def assemble(self, example):
        raise NotImplementedError

    def make_emulator(self, example):
        raise NotImplementedError

    def write_register(self, uc, name, value):
        raise NotImplementedError

    def read_register(self, uc, name):
        raise NotImplementedError

    def start(self, uc, example, code):
        raise NotImplementedError

    def run(self, example):
        keystone, unicorn = self.modules()
        code, count = self.assemble(example)
        uc = self.make_emulator(example)
        uc.mem_map(self.CODE, self.CODE_SIZE)
        uc.mem_map(self.DATA, self.DATA_SIZE)
        uc.mem_write(self.CODE, code)
        self.prepare(uc, example)
        for name, value in example.get("before", []):
            if name.startswith("["):
                width = (len(value) - 2) // 2
                uc.mem_write(split_memory(name), parse_value(value).to_bytes(width, self.endian))
            else:
                self.write_register(uc, name, parse_value(value))
        self.finish_setup(uc, example)
        self.start(uc, example, code, count)
        result = []
        for spec in example["report"]:
            name, width = parse_name(spec)
            if name.startswith("["):
                width = width or self.memory_width
                data = bytes(uc.mem_read(split_memory(name), width))
                result.append([name, f"0x{int.from_bytes(data, self.endian):0{2 * width}x}"])
            else:
                result.append([name, self.format(name, self.read_register(uc, name))])
        return result

    def prepare(self, uc, example):
        pass

    def finish_setup(self, uc, example):
        pass


class X86Runner(UnicornRunner):
    family = "x86"
    pad = {"xmm": 32, "ymm": 64, "mm": 16}
    FLAGS = {"CF": 0, "PF": 2, "AF": 4, "ZF": 6, "SF": 7, "DF": 10, "OF": 11}

    def flag_names(self):
        return self.FLAGS

    def _consts(self):
        from unicorn import x86_const
        return x86_const

    def assemble(self, example):
        from keystone import Ks, KS_ARCH_X86, KS_MODE_64
        encoding, count = Ks(KS_ARCH_X86, KS_MODE_64).asm(example["asm"], self.CODE)
        if not encoding:
            raise ValueError(f"cannot assemble {example['asm']!r}")
        return bytes(encoding), count

    def make_emulator(self, example):
        from unicorn import Uc, UC_ARCH_X86, UC_MODE_64
        return Uc(UC_ARCH_X86, UC_MODE_64)

    def register(self, name):
        c = self._consts()
        constant = getattr(c, "UC_X86_REG_" + name.upper(), None)
        if constant is None:
            raise ValueError(f"unknown x86 register {name!r}")
        return constant

    def prepare(self, uc, example):
        c = self._consts()
        uc.reg_write(c.UC_X86_REG_RSP, self.STACK)
        self.eflags = 0x2
        # The state a process starts with: x87 as fninit leaves it (control
        # word 0x037F, empty stack) and MXCSR with every exception masked.
        for name, value in (("FPCW", 0x37F), ("FPSW", 0), ("FPTAG", 0xFFFF), ("MXCSR", 0x1F80)):
            constant = getattr(c, "UC_X86_REG_" + name, None)
            if constant is not None:
                uc.reg_write(constant, value)

    def write_register(self, uc, name, value):
        if name in self.FLAGS:
            self.eflags = (self.eflags & ~(1 << self.FLAGS[name])) | (value << self.FLAGS[name])
            return
        uc.reg_write(self.register(name), value)

    def finish_setup(self, uc, example):
        c = self._consts()
        uc.reg_write(c.UC_X86_REG_EFLAGS, self.eflags)

    def read_register(self, uc, name):
        c = self._consts()
        if name in self.FLAGS:
            return (uc.reg_read(c.UC_X86_REG_EFLAGS) >> self.FLAGS[name]) & 1
        value = uc.reg_read(self.register(name))
        if isinstance(value, tuple):  # st(i): (mantissa, exponent word)
            raise ValueError("x87 registers are not reported")
        return value

    def start(self, uc, example, code, count):
        text = example["asm"].lower()
        repeats = re.search(r"\b(rep|repe|repz|repne|repnz|loop|loope|loopne)\b", text)
        end = self.CODE + len(code)
        if repeats:
            uc.emu_start(self.CODE, end)
        else:
            uc.emu_start(self.CODE, end, count=count)

    @staticmethod
    def encodes_vex(asm):
        """True when an instruction of the example is VEX or EVEX encoded.

        In 64-bit mode the first byte 0xC4, 0xC5 or 0x62 means nothing else. Each
        line is assembled on its own; a line that cannot stand alone (a jump to a
        label of the example, a directive) is not VEX."""
        try:
            from keystone import Ks, KS_ARCH_X86, KS_MODE_64
        except ImportError:  # the Unicorn runner reports the missing module as Unavailable
            return False
        assembler = Ks(KS_ARCH_X86, KS_MODE_64)
        for line in re.split(r"[\n;]", asm):
            line = re.sub(r"^\s*[A-Za-z_.$][\w.$]*:", "", line).strip()
            if not line:
                continue
            try:
                encoding, _ = assembler.asm(line)
            except Exception:  # noqa: BLE001 - Keystone raises for anything it cannot encode on its own
                continue
            if encoding and encoding[0] in (0xC4, 0xC5, 0x62):
                return True
        return False

    def run(self, example):
        """Unicorn is QEMU 5: it has no AVX, FMA or BMI2. An instruction it
        rejects goes to the native oracle instead of failing the example.

        Unicorn also decodes some VEX instructions as their legacy SSE forms
        without raising an error: vzeroupper does nothing and a 128-bit VEX
        instruction leaves the upper half of the register alone. Every VEX or
        EVEX example therefore runs on the native oracle, never on Unicorn."""
        if self.force_native or self.encodes_vex(example["asm"]):
            return self.native.run(example)
        try:
            return super().run(example)
        except Unavailable:
            raise
        except Exception as error:  # noqa: BLE001 - only Unicorn's invalid-instruction error falls back
            if type(error).__name__ == "UcError" and getattr(error, "errno", None) == 10:
                return self.native.run(example)
            raise

    force_native = False
    native = None


def general_register_names():
    """The general-purpose registers' names by width: 64, 32, 16 and 8 bits, in encoding order."""
    high = range(8, 16)
    return ((8, ("rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi") + tuple(f"r{n}" for n in high)),
            (4, ("eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi") + tuple(f"r{n}d" for n in high)),
            (2, ("ax", "cx", "dx", "bx", "sp", "bp", "si", "di") + tuple(f"r{n}w" for n in high)),
            (1, ("al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil") + tuple(f"r{n}b" for n in high)))


def general_register_widths():
    """name -> (index in encoding order, width in bytes)"""
    return {name: (index, width) for width, names in general_register_names() for index, name in enumerate(names)}


class NativeX86Runner(Runner):
    """Runs an example on x86-64 itself.

    clang assembles a one-example harness for the x86_64 slice and Apple's
    Rosetta 2 executes it (macOS 15 and later implement AVX2, FMA and BMI that
    Unicorn lacks). The harness maps the examples' data page, loads the
    `before` state, runs the instruction and prints the registers, the flags
    and the page; this runner picks the `report` names out of that dump."""
    family = "x86"
    pad = X86Runner.pad
    BASE = 0x10000000  # Rosetta cannot map the low pages the Unicorn runner uses
    VISIBLE = 0x2000   # bytes of the data page loaded before and dumped after
    GPRS = ("rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi") + tuple(f"r{n}" for n in range(8, 16))
    WIDTHS = general_register_widths()
    _checked = None

    def flag_names(self):
        return X86Runner.FLAGS

    def check_available(self):
        if NativeX86Runner._checked is None:
            NativeX86Runner._checked = self._probe()
        if NativeX86Runner._checked:
            raise Unavailable(NativeX86Runner._checked)

    @staticmethod
    def _probe():
        if sys.platform != "darwin":
            return "the native x86-64 oracle needs macOS (clang and Rosetta 2)"
        if not shutil.which("clang"):
            return "clang is not installed"
        if platform.machine() == "arm64":
            done = subprocess.run(["arch", "-x86_64", "/usr/bin/true"], capture_output=True)
            if done.returncode != 0:
                return "Rosetta 2 is not installed (softwareupdate --install-rosetta)"
        return ""

    def native_address(self, address):
        low, size = UnicornRunner.DATA, UnicornRunner.DATA_SIZE
        return address - low + self.BASE if low <= address < low + size else address

    def native_text(self, text):
        """The example's memory operands name the Unicorn data page; point them at the harness page."""
        def shift(match):
            return re.sub(r"0x[0-9a-fA-F]+", lambda n: hex(self.native_address(int(n.group(0), 16))), match.group(0))
        return re.sub(r"\[[^\]]*\]", shift, text)

    STRING_OPERANDS = {"movs": ("rsi", "rdi"), "cmps": ("rsi", "rdi"), "lods": ("rsi",), "stos": ("rdi",), "scas": ("rdi",),
                       "ins": ("rdi",), "outs": ("rsi",), "xlat": ("rbx",)}

    def pointer_registers(self, asm):
        """The registers the instruction dereferences: those inside brackets and the implicit operands of the string instructions."""
        text = asm.lower()
        names = set()
        for bracket in re.findall(r"\[[^\]]*\]", text):
            for token in re.findall(r"[a-z][a-z0-9]*", bracket):
                if token in self.WIDTHS:
                    names.add(self.GPRS[self.WIDTHS[token][0]])
        words = [w for w in re.split(r"[\s,]+", text) if w and w not in ("rep", "repe", "repz", "repne", "repnz", "lock")]
        if words:
            stem = re.sub(r"[bwdq]$", "", words[0]) if re.match(r"^(movs|cmps|lods|stos|scas|ins|outs)[bwdq]?$", words[0]) else words[0].rstrip("b")
            names.update(self.STRING_OPERANDS.get(stem, ()))
        return names

    def source(self, example):
        pointers = self.pointer_registers(example["asm"])
        gprs = [0] * 16
        vectors = [0] * 16
        flags = 0x2
        memory = bytearray(self.VISIBLE)
        for name, value in example.get("before", []):
            number = parse_value(value)
            if name.startswith("["):
                shown, width = parse_name(name)
                offset = self.native_address(split_memory(shown)) - self.BASE
                size = width or (len(value) - 2) // 2
                if not 0 <= offset < self.VISIBLE - size + 1:
                    raise ValueError(f"{name} lies outside the {self.VISIBLE:#x} bytes of data page the harness loads")
                memory[offset:offset + size] = number.to_bytes(size, "little")
            elif name in X86Runner.FLAGS:
                flags = (flags & ~(1 << X86Runner.FLAGS[name])) | (number << X86Runner.FLAGS[name])
            elif name.startswith(("xmm", "ymm")) and name[3:].isdigit() and int(name[3:]) < 16:
                vectors[int(name[3:])] = number
            elif name in self.WIDTHS:
                index, width = self.WIDTHS[name]
                parent = self.GPRS[index]
                if parent in ("rsp", "rbp"):
                    raise ValueError(f"the native harness keeps its own stack and frame pointer, it cannot set {name}")
                if parent in pointers and UnicornRunner.DATA <= number < UnicornRunner.DATA + UnicornRunner.DATA_SIZE:
                    raise ValueError(f"{name} = {value} is a pointer into the data page; the native harness cannot relocate registers")
                gprs[index] = (gprs[index] & ~((1 << 8 * width) - 1)) | (number & ((1 << 8 * width) - 1))
            else:
                raise ValueError(f"the native harness cannot set {name!r}")

        def blob(label, data, align=32):
            lines = [f".balign {align}", f"{label}:"]
            for start in range(0, len(data), 16):
                lines.append("  .byte " + ",".join(str(b) for b in data[start:start + 16]))
            return lines

        out = [".intel_syntax noprefix", ".section __DATA,__data"]
        out += blob("init_gpr", b"".join(v.to_bytes(8, "little") for v in gprs))
        out += blob("init_vec", b"".join(v.to_bytes(32, "little") for v in vectors))
        out += blob("init_mem", bytes(memory))
        out += [".balign 32", "out_gpr:", "  .space 128", "out_flags:", "  .space 32", "out_vec:", "  .space 512", "out_mem:", f"  .space {self.VISIBLE}",
                ".text", ".globl _main", "_main:", "  push rbp", "  mov rbp, rsp",
                f"  mov edi, {self.BASE:#x}", "  mov esi, 0x10000", "  mov edx, 3", "  mov ecx, 0x1012", "  mov r8d, -1", "  xor r9d, r9d", "  call _mmap",
                f"  mov rcx, {self.BASE:#x}", "  cmp rax, rcx", "  jne 9f",
                "  lea rsi, [rip + init_mem]", "  mov rdi, rcx", f"  mov ecx, {self.VISIBLE:#x}", "  cld", "  rep movsb"]
        out += [f"  vmovups ymm{n}, [rip + init_vec + {32 * n}]" for n in range(16)]
        out += [f"  push {flags:#x}", "  popfq"]
        out += [f"  mov {self.GPRS[n]}, [rip + init_gpr + {8 * n}]" for n in range(16) if self.GPRS[n] not in ("rsp", "rbp")]
        out += ["  .p2align 4", f"  {self.native_text(example['asm'])}"]
        out += [f"  mov [rip + out_gpr + {8 * n}], {self.GPRS[n]}" for n in range(16)]
        out += ["  pushfq", "  pop rax", "  mov [rip + out_flags], rax"]
        out += [f"  vmovups [rip + out_vec + {32 * n}], ymm{n}" for n in range(16)]
        out += ["  lea rsi, [rip + out_mem]", f"  mov rdi, {self.BASE:#x}", "  xchg rsi, rdi", f"  mov ecx, {self.VISIBLE:#x}", "  cld", "  rep movsb",
                "  mov edi, 1", "  lea rsi, [rip + out_gpr]", f"  mov edx, {128 + 32 + 512 + self.VISIBLE}", "  call _write",
                "  xor eax, eax", "  pop rbp", "  ret", "9:", "  mov eax, 1", "  pop rbp", "  ret", ""]
        return "\n".join(out)

    def run(self, example):
        self.check_available()
        with tempfile.TemporaryDirectory(prefix="isa_native_") as work:
            source = Path(work) / "example.s"
            program = Path(work) / "example"
            source.write_text(self.source(example), encoding="utf-8")
            built = subprocess.run(["clang", "-arch", "x86_64", "-Wl,-pagezero_size,0x1000", "-x", "assembler", str(source), "-o", str(program)],
                                   capture_output=True, text=True)
            if built.returncode != 0:
                raise ValueError(f"cannot assemble {example['asm']!r}: {built.stderr.strip().splitlines()[-1] if built.stderr.strip() else built.returncode}")
            command = ["arch", "-x86_64", str(program)] if platform.machine() == "arm64" else [str(program)]
            done = subprocess.run(command, capture_output=True, timeout=60)
        expected = 128 + 32 + 512 + self.VISIBLE
        if done.returncode != 0 or len(done.stdout) != expected:
            raise ValueError(f"the native run failed (exit {done.returncode}, {len(done.stdout)} of {expected} bytes)")
        data = done.stdout
        gprs, flags, vectors, memory = data[:128], data[128:136], data[160:672], data[672:]
        result = []
        for spec in example["report"]:
            name, width = parse_name(spec)
            if name.startswith("["):
                width = width or self.memory_width
                offset = self.native_address(split_memory(name)) - self.BASE
                result.append([name, f"0x{int.from_bytes(memory[offset:offset + width], 'little'):0{2 * width}x}"])
            elif name in X86Runner.FLAGS:
                result.append([name, str((int.from_bytes(flags, "little") >> X86Runner.FLAGS[name]) & 1)])
            elif name.startswith(("xmm", "ymm")) and name[3:].isdigit() and int(name[3:]) < 16:
                size = 16 if name.startswith("xmm") else 32
                start = 32 * int(name[3:])
                result.append([name, self.format(name, int.from_bytes(vectors[start:start + size], "little"))])
            elif name in self.WIDTHS:
                index, size = self.WIDTHS[name]
                result.append([name, self.format(name, int.from_bytes(gprs[8 * index:8 * index + size], "little"))])
            else:
                raise ValueError(f"the native harness cannot report {name!r}")
        return result


def find_tool(name):
    """A LLVM tool on PATH, in a Homebrew/distribution LLVM, or in NeverD's own LLVM cache."""
    found = shutil.which(name)
    if found:
        return found
    roots = [Path("/opt/homebrew/opt/llvm/bin"), Path("/usr/local/opt/llvm/bin")]
    roots += sorted(Path("/usr/lib").glob("llvm-*/bin"), reverse=True)
    roots += sorted(Path.home().glob(".cache/neverd-llvm/*/*/*/bin"), reverse=True)
    for root in roots:
        if (root / name).is_file():
            return str(root / name)
    return None


def assemble_with_llvm_mc(triple, attributes, text, extra=()):
    """The machine code of every instruction llvm-mc assembles from `text`, in memory order."""
    tool = find_tool("llvm-mc")
    if tool is None:
        raise Unavailable("llvm-mc is not installed")
    command = [tool, f"-triple={triple}", "-show-encoding", *extra]
    if attributes:
        command.append(f"-mattr={attributes}")
    done = subprocess.run(command, input=text, capture_output=True, text=True)
    if done.returncode != 0:
        detail = (done.stderr.strip().splitlines() or [str(done.returncode)])[0]
        raise ValueError(f"cannot assemble {text.strip()!r}: {detail}")
    codes = []
    for encoding in re.findall(r"encoding: \[([^\]]*)\]", done.stdout):
        codes.append(bytes(int(item, 16) for item in re.findall(r"0x[0-9a-fA-F]{1,2}", encoding)))
    if not codes:
        raise ValueError(f"llvm-mc produced no code for {text.strip()!r}")
    return codes


def defines_label(text):
    """True when `text` has a line that is only a label: the example branches, so its code must be linked."""
    return re.search(r"^\s*[A-Za-z_.$][\w.$]*:\s*$", text, re.M) is not None


class Arm64Runner(UnicornRunner):
    """AArch64 in Unicorn's `max` CPU model (every Armv8 extension QEMU 5 implements:
    atomics, dot product, half-precision, pointer authentication, crypto).
    Not covered: SVE and SME, the Armv8.6 matrix and BFloat16 extensions, MTE."""
    family = "arm64"
    ATTRIBUTES = ("+v8.5a,+crypto,+aes,+sha2,+sha3,+sm4,+i8mm,+lse,+rcpc,+dotprod,+fullfp16,+fp16fml,+crc,+pauth,"
                  "+flagm,+altnzcv,+sb,+ssbs,+predres,+rand,+fptoint,+jsconv,+complxnum,+rdm,+lor,+ccpp,+ccdp,+uaops")
    FLAGS = {"N": 31, "Z": 30, "C": 29, "V": 28}
    ALIASES = {"fp": "x29", "lr": "x30"}
    VECTOR_WIDTHS = {"v": 16, "q": 16, "d": 8, "s": 4, "h": 2, "b": 1}
    VECTOR = re.compile(r"^([vqdshb])(\d|[12]\d|3[01])$")
    GENERAL = re.compile(r"^([xw])(\d|[12]\d|30)$")

    def flag_names(self):
        return self.FLAGS

    def _consts(self):
        from unicorn import arm64_const
        return arm64_const

    LIMIT = 4096  # instructions: a loop that never ends is an error, not a hang

    def assemble(self, example):
        text = example["asm"].replace(";", "\n")
        if defines_label(text):  # a branch to a label is resolved by the object file, not by -show-encoding
            return assemble_object("aarch64-linux-gnu", self.ATTRIBUTES, text + "\n"), self.LIMIT
        codes = assemble_with_llvm_mc("aarch64", self.ATTRIBUTES, text)
        return b"".join(codes), len(codes)

    def make_emulator(self, example):
        from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM
        from unicorn.arm64_const import UC_CPU_ARM64_MAX
        uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        uc.ctl_set_cpu_model(UC_CPU_ARM64_MAX)
        return uc

    def prepare(self, uc, example):
        c = self._consts()
        uc.reg_write(c.UC_ARM64_REG_CPACR_EL1, 0x300000)  # FP and Advanced SIMD are not trapped
        uc.reg_write(c.UC_ARM64_REG_SP, self.STACK)
        self.nzcv = 0  # Unicorn starts with Z set; an example states the flags it needs
        for name in ("FPCR", "FPSR"):
            uc.reg_write(getattr(c, "UC_ARM64_REG_" + name), 0)

    def general(self, name):
        c = self._consts()
        name = self.ALIASES.get(name, name)
        if name == "sp":
            return c.UC_ARM64_REG_SP, 8
        match = self.GENERAL.match(name)
        if match:
            return getattr(c, f"UC_ARM64_REG_X{match.group(2)}"), 8 if match.group(1) == "x" else 4
        return None

    def vector(self, name):
        match = self.VECTOR.match(name)
        if not match:
            return None
        return getattr(self._consts(), f"UC_ARM64_REG_Q{match.group(2)}"), self.VECTOR_WIDTHS[match.group(1)]

    def write_register(self, uc, name, value):
        c = self._consts()
        if name in self.FLAGS:
            self.nzcv = (self.nzcv & ~(1 << self.FLAGS[name])) | (value << self.FLAGS[name])
            return
        if name in ("FPCR", "FPSR"):
            uc.reg_write(getattr(c, "UC_ARM64_REG_" + name), value)
            return
        general = self.general(name)
        if general:
            register, width = general
            uc.reg_write(register, value & ((1 << 8 * width) - 1))
            return
        vector = self.vector(name)
        if vector and name[0] in "vq":
            uc.reg_write(vector[0], value)
            return
        raise ValueError(f"cannot set {name!r}: give a vector register by its v name")

    def finish_setup(self, uc, example):
        uc.reg_write(self._consts().UC_ARM64_REG_NZCV, self.nzcv)

    def read_register(self, uc, name):
        c = self._consts()
        if name in self.FLAGS:
            return (uc.reg_read(c.UC_ARM64_REG_NZCV) >> self.FLAGS[name]) & 1
        if name in ("FPCR", "FPSR"):
            return uc.reg_read(getattr(c, "UC_ARM64_REG_" + name))
        if name == "pc":
            return uc.reg_read(c.UC_ARM64_REG_PC)
        general = self.general(name)
        if general:
            register, width = general
            return uc.reg_read(register) & ((1 << 8 * width) - 1)
        vector = self.vector(name)
        if vector:
            register, width = vector
            return uc.reg_read(register) & ((1 << 8 * width) - 1)
        raise ValueError(f"unknown AArch64 register {name!r}")

    def format(self, name, value):
        vector = self.VECTOR.match(name)
        if vector:
            return f"0x{value:0{2 * self.VECTOR_WIDTHS[vector.group(1)]}x}"
        return super().format(name, value)

    def start(self, uc, example, code, count):
        uc.emu_start(self.CODE, self.CODE + len(code), count=count)


class ArmRunner(UnicornRunner):
    """A32, and T32 for an example whose `mode` is "thumb", in Unicorn's `max` CPU model
    (VFPv4, NEON, hardware divide, CRC32). `ge` names the four GE flags (CPSR[19:16]) the
    parallel add and subtract instructions set. The AES and SHA instructions have no examples."""
    family = "arm"
    TRIPLES = {"arm": "armv7a-linux-gnueabihf", "thumb": "thumbv7a-linux-gnueabihf"}
    FLAGS = {"N": 31, "Z": 30, "C": 29, "V": 28, "Q": 27}
    GE_SHIFT = 16
    ALIASES = {"r13": "sp", "r14": "lr", "r15": "pc", "fp": "r11", "ip": "r12", "sb": "r9", "sl": "r10"}
    GENERAL = re.compile(r"^(r\d|r1[0-2]|sp|lr)$")
    FLOAT = re.compile(r"^([sd](\d|[12]\d|3[01])|q(\d|1[0-5]))$")

    def flag_names(self):
        return self.FLAGS

    def _consts(self):
        from unicorn import arm_const
        return arm_const

    def thumb(self, example):
        return example.get("mode") == "thumb"

    LIMIT = 4096  # instructions: a loop that never ends is an error, not a hang

    def assemble(self, example):
        text = example["asm"].replace(";", "\n")
        triple = self.TRIPLES["thumb" if self.thumb(example) else "arm"]
        linked = defines_label(text)  # a branch to a label is resolved by the object file, not by -show-encoding
        try:
            if linked:
                return assemble_object(triple, "", text + "\n", extra=("-mcpu=cortex-a15",)), self.LIMIT
            codes = assemble_with_llvm_mc(triple, "", text, extra=("-mcpu=cortex-a15",))
        except ValueError:
            # The Armv8 AArch32 additions (vrint*, vcvta, vsel, vmaxnm) need a v8 core.
            v8 = triple.replace("v7a", "v8a")
            if linked:
                return assemble_object(v8, "", text + "\n", extra=("-mcpu=cortex-a57",)), self.LIMIT
            codes = assemble_with_llvm_mc(v8, "", text, extra=("-mcpu=cortex-a57",))
        return b"".join(codes), len(codes)

    def make_emulator(self, example):
        from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_MODE_THUMB
        from unicorn.arm_const import UC_CPU_ARM_MAX
        uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB if self.thumb(example) else UC_MODE_ARM)
        uc.ctl_set_cpu_model(UC_CPU_ARM_MAX)
        return uc

    def prepare(self, uc, example):
        c = self._consts()
        uc.reg_write(c.UC_ARM_REG_C1_C0_2, 0xF00000)  # CP10 and CP11 (VFP, NEON) are not trapped
        uc.reg_write(c.UC_ARM_REG_FPEXC, 0x40000000)
        uc.reg_write(c.UC_ARM_REG_SP, self.STACK)
        self.cpsr_flags = 0  # an example states the flags it needs

    def register(self, name):
        c = self._consts()
        name = self.ALIASES.get(name, name)
        if self.GENERAL.match(name):
            return getattr(c, "UC_ARM_REG_" + name.upper())
        match = self.FLOAT.match(name)
        if match:
            return getattr(c, "UC_ARM_REG_" + name.upper())
        if name == "fpscr":
            return c.UC_ARM_REG_FPSCR
        raise ValueError(f"unknown ARM register {name!r}")

    def write_register(self, uc, name, value):
        if name in self.FLAGS:
            self.cpsr_flags = (self.cpsr_flags & ~(1 << self.FLAGS[name])) | (value << self.FLAGS[name])
            return
        if name == "ge":  # the four GE flags, CPSR[19:16], set by the parallel add and subtract instructions
            self.cpsr_flags = (self.cpsr_flags & ~(0xF << self.GE_SHIFT)) | ((value & 0xF) << self.GE_SHIFT)
            return
        width = 16 if name.startswith("q") else 8 if name.startswith("d") else 4
        uc.reg_write(self.register(name), value & ((1 << 8 * width) - 1))

    def finish_setup(self, uc, example):
        c = self._consts()
        cpsr = uc.reg_read(c.UC_ARM_REG_CPSR) & 0x07FFFFFF
        uc.reg_write(c.UC_ARM_REG_CPSR, cpsr | self.cpsr_flags)

    def read_register(self, uc, name):
        c = self._consts()
        if name in self.FLAGS:
            return (uc.reg_read(c.UC_ARM_REG_CPSR) >> self.FLAGS[name]) & 1
        if name == "ge":
            return (uc.reg_read(c.UC_ARM_REG_CPSR) >> self.GE_SHIFT) & 0xF
        if name == "pc":
            return uc.reg_read(c.UC_ARM_REG_PC)
        width = 16 if name.startswith("q") else 8 if name.startswith("d") else 4
        return uc.reg_read(self.register(name)) & ((1 << 8 * width) - 1)

    def format(self, name, value):
        float_register = self.FLOAT.match(name)
        if float_register:  # an s, d or q register shows every byte it holds
            width = {"s": 8, "d": 16, "q": 32}[name[0]]
            return f"0x{value:0{width}x}"
        return super().format(name, value)

    def start(self, uc, example, code, count):
        begin = self.CODE | 1 if self.thumb(example) else self.CODE
        uc.emu_start(begin, self.CODE + len(code), count=count)


# The relocations of an A32 branch (PC24, CALL, JUMP24): the word offset to the target is the low 24 bits.
ARM_BRANCH_RELOCATIONS = (1, 28, 29)


def link_arm_branches(text, relocations, symbols, text_index):
    """`text` with every A32 branch relocation against `.text` resolved, as a linker loading it at 0 would.

    LLVM keeps a relocation for every `bl`, so a linker can interwork; for a target in the same
    section the answer is known, and any other relocation is a hole the code would run with."""
    text = bytearray(text)
    for offset, info in struct.iter_unpack("<II", relocations):
        kind, index = info & 0xFF, info >> 8
        _, value, _, _, _, section = struct.unpack_from("<IIIBBH", symbols, index * 16)
        if kind not in ARM_BRANCH_RELOCATIONS or section != text_index:
            raise ValueError("a branch target was left unresolved (a relocation against .text)")
        (word,) = struct.unpack_from("<I", text, offset)
        addend = ((word & 0xFFFFFF) ^ 0x800000) - 0x800000  # the assembler stored target - 8 words
        distance = value + addend * 4 - offset
        struct.pack_into("<I", text, offset, (word & 0xFF000000) | ((distance >> 2) & 0xFFFFFF))
    return bytes(text)


def elf_text_section(image):
    """The code in the `.text` section of an ELF relocatable of either width and byte order.

    A relocation against it means a branch target was left to a linker; the bytes would run
    with holes in them, so that is an error, except for an A32 `bl` (see `link_arm_branches`)."""
    wide = image[4] == 2
    order = ">" if image[5] == 2 else "<"
    if wide:
        (table,) = struct.unpack_from(order + "Q", image, 0x28)
        size, count, names = struct.unpack_from(order + "HHH", image, 0x3A)
        layout = order + "IIQQQQIIQQ"
    else:
        (table,) = struct.unpack_from(order + "I", image, 0x20)
        size, count, names = struct.unpack_from(order + "HHH", image, 0x2E)
        layout = order + "10I"
    # name, type, flags, address, offset, size, link, ...
    sections = [struct.unpack_from(layout, image, table + index * size) for index in range(count)]
    strings = sections[names][4]
    text = relocations = None
    text_index = 0
    for index, section in enumerate(sections):
        start = strings + section[0]
        name = image[start:image.index(b"\0", start)].decode()
        if name == ".text":
            text, text_index = image[section[4]:section[4] + section[5]], index
        elif name in (".rela.text", ".rel.text") and section[5]:
            relocations = (name, image[section[4]:section[4] + section[5]], section[6])
    if not text:
        raise ValueError("the assembly produced no code")
    if relocations:
        name, entries, table_index = relocations
        little_arm_32 = not wide and order == "<" and struct.unpack_from("<H", image, 0x12)[0] == 40
        if name != ".rel.text" or not little_arm_32:
            raise ValueError("a branch target was left unresolved (a relocation against .text)")
        symbols = sections[table_index]
        text = link_arm_branches(text, entries, image[symbols[4]:symbols[4] + symbols[5]], text_index)
    return text


def assemble_object(triple, attributes, text, extra=()):
    """The machine code llvm-mc assembles from `text`, branch targets resolved.

    `-show-encoding` leaves a branch to a label as a fixup; an object file
    resolves it, so the examples of the families with PC-relative branches
    are assembled that way."""
    tool = find_tool("llvm-mc")
    if tool is None:
        raise Unavailable("llvm-mc is not installed")
    command = [tool, f"-triple={triple}", "-filetype=obj", "-o", "-", *extra]
    if attributes:
        command.append(f"-mattr={attributes}")
    done = subprocess.run(command, input=text.encode(), capture_output=True)
    if done.returncode != 0:
        lines = done.stderr.decode(errors="replace").strip().splitlines()
        raise ValueError(f"cannot assemble {text.strip()!r}: {lines[0] if lines else done.returncode}")
    return elf_text_section(done.stdout)


class MipsRunner(UnicornRunner):
    """MIPS32 release 2, and MIPS64 release 2 for an example whose `mode` is "mips64" (64-bit
    registers, double-precision floats); little-endian, FPU on, delay slots written out by the
    example (`.set noreorder`). Not covered: DSP, MSA, microMIPS, release 6."""
    family = "mips"
    # The o32 register names ($t0 is register 8) on both, so a name means the same register in both modes.
    TARGETS = {False: ("mipsel-linux-gnu", "mips32r2"), True: ("mips64el-linux-gnu", "mips64r2")}
    NAMES = ("zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
             "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra")
    FLOAT = re.compile(r"^f(\d|[12]\d|3[01])$")
    LIMIT = 4096  # instructions: a loop that never ends is an error, not a hang

    def wide(self, example):
        return example.get("mode") == "mips64"

    def _consts(self):
        from unicorn import mips_const
        return mips_const

    def assemble(self, example):
        triple, cpu = self.TARGETS[self.wide(example)]
        text = ".set noreorder\n.set noat\n" + example["asm"].replace(";", "\n") + "\n"
        return assemble_object(triple, "", text, extra=(f"-mcpu={cpu}", "-target-abi=o32")), self.LIMIT

    def make_emulator(self, example):
        from unicorn import Uc, UC_ARCH_MIPS, UC_MODE_LITTLE_ENDIAN, UC_MODE_MIPS32, UC_MODE_MIPS64
        c = self._consts()
        wide = self.wide(example)
        uc = Uc(UC_ARCH_MIPS, (UC_MODE_MIPS64 if wide else UC_MODE_MIPS32) | UC_MODE_LITTLE_ENDIAN)
        uc.ctl_set_cpu_model(c.UC_CPU_MIPS64_MIPS64R2_GENERIC if wide else c.UC_CPU_MIPS32_74KF)
        return uc

    def prepare(self, uc, example):
        c = self._consts()
        status = uc.reg_read(c.UC_MIPS_REG_CP0_STATUS) | 1 << 29  # CU1: the FPU can be used
        if self.wide(example):
            status |= 1 << 26  # FR: 32 double-precision registers
        uc.reg_write(c.UC_MIPS_REG_CP0_STATUS, status)
        uc.reg_write(c.UC_MIPS_REG_SP, self.STACK)
        self.width = 8 if self.wide(example) else 4

    def register(self, name):
        name = name.lstrip("$")
        name = "fp" if name == "s8" else name
        if name in self.NAMES or name in ("hi", "lo", "pc") or self.FLOAT.match(name):
            return getattr(self._consts(), "UC_MIPS_REG_" + name.upper())
        raise ValueError(f"unknown MIPS register {name!r}")

    def write_register(self, uc, name, value):
        uc.reg_write(self.register(name), value & ((1 << 8 * self.width) - 1))

    def read_register(self, uc, name):
        return uc.reg_read(self.register(name)) & ((1 << 8 * self.width) - 1)

    def format(self, name, value):
        if self.FLOAT.match(name.lstrip("$")):  # a float register shows every byte it holds
            return f"0x{value:0{2 * self.width}x}"
        return super().format(name, value)

    def start(self, uc, example, code, count):
        uc.emu_start(self.CODE, self.CODE + len(code), count=count)


class RiscvRunner(UnicornRunner):
    """RV64GC, or RV32GC for an example whose `mode` is "rv32", with the floating-point unit on.
    Not covered: the vector and bit-manipulation extensions."""
    family = "riscv"
    TARGETS = {False: "riscv64", True: "riscv32"}
    ATTRIBUTES = "+m,+a,+f,+d,+c,-relax"
    ALIASES = {"fp": "s0"}
    GENERAL = re.compile(r"^(x(\d|[12]\d|3[01])|zero|ra|sp|gp|tp|t[0-6]|s(\d|1[01])|a[0-7])$")
    FLOAT = re.compile(r"^f(t(\d|1[01])|s(\d|1[01])|a[0-7]|(\d|[12]\d|3[01]))$")
    SPECIAL = {"fcsr": "FCSR", "frm": "FRM", "fflags": "FFLAGS", "pc": "PC"}
    LIMIT = 4096

    def narrow(self, example):
        return example.get("mode") == "rv32"

    def _consts(self):
        from unicorn import riscv_const
        return riscv_const

    def assemble(self, example):
        text = example["asm"].replace(";", "\n") + "\n"
        return assemble_object(self.TARGETS[self.narrow(example)], self.ATTRIBUTES, text), self.LIMIT

    def make_emulator(self, example):
        from unicorn import Uc, UC_ARCH_RISCV, UC_MODE_RISCV32, UC_MODE_RISCV64
        return Uc(UC_ARCH_RISCV, UC_MODE_RISCV32 if self.narrow(example) else UC_MODE_RISCV64)

    def prepare(self, uc, example):
        c = self._consts()
        uc.reg_write(c.UC_RISCV_REG_MSTATUS, 0x6000)  # FS: the floating-point unit is dirty, so usable
        uc.reg_write(c.UC_RISCV_REG_SP, self.STACK)
        self.width = 4 if self.narrow(example) else 8

    def register(self, name):
        name = self.ALIASES.get(name, name)
        if name in self.SPECIAL:
            return getattr(self._consts(), "UC_RISCV_REG_" + self.SPECIAL[name])
        if self.GENERAL.match(name) or self.FLOAT.match(name):
            return getattr(self._consts(), "UC_RISCV_REG_" + name.upper())
        raise ValueError(f"unknown RISC-V register {name!r}")

    def size(self, name):
        if self.FLOAT.match(name):
            return 8
        return 4 if name in ("fcsr", "frm", "fflags") else self.width

    def write_register(self, uc, name, value):
        uc.reg_write(self.register(name), value & ((1 << 8 * self.size(name)) - 1))

    def read_register(self, uc, name):
        return uc.reg_read(self.register(name)) & ((1 << 8 * self.size(name)) - 1)

    def format(self, name, value):
        if self.FLOAT.match(name):  # a float register shows every byte it holds
            return f"0x{value:016x}"
        return super().format(name, value)

    def start(self, uc, example, code, count):
        uc.emu_start(self.CODE, self.CODE + len(code), count=count)


class PpcRunner(UnicornRunner):
    """32-bit PowerPC, big-endian, with the floating-point unit on. The condition register is
    reported a field at a time (`cr0` to `cr7`, four bits: LT, GT, EQ, SO) and XER as the flags
    `so`, `ov` and `ca`. Not covered: the 64-bit instructions (Unicorn does not run them), AltiVec, VSX.

    Unicorn keeps the carry and overflow bits outside the XER register it lets a script read or
    write, so those flags go through the instructions that do see them: `mtxer` before the
    example sets them, `mfxer` after it reads them (both run from a scratch area, with r31
    borrowed and given back, so the example's own code and registers are untouched)."""
    family = "ppc"
    endian = "big"
    GENERAL = re.compile(r"^r(\d|[12]\d|3[01])$")
    FLOAT = re.compile(r"^f(\d|[12]\d|3[01])$")
    FIELD = re.compile(r"^cr([0-7])$")
    XER_FLAGS = {"so": 31, "ov": 30, "ca": 29}
    SPECIAL = {"lr": "LR", "ctr": "CTR", "cr": "CR", "xer": "XER", "fpscr": "FPSCR", "msr": "MSR"}
    LIMIT = 4096
    SCRATCH = UnicornRunner.CODE + 0x8000  # holds `mtxer 31` then `mfxer 31`, clear of the example's code
    xer_in = {}
    xer_out = None

    def _consts(self):
        from unicorn import ppc_const
        return ppc_const

    def flag_names(self):
        return self.XER_FLAGS

    def assemble(self, example):
        text = example["asm"].replace(";", "\n") + "\n"
        return assemble_object("powerpc", "", text), self.LIMIT

    def make_emulator(self, example):
        from unicorn import Uc, UC_ARCH_PPC, UC_MODE_BIG_ENDIAN, UC_MODE_PPC32
        return Uc(UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN)

    def prepare(self, uc, example):
        c = self._consts()
        uc.reg_write(c.UC_PPC_REG_MSR, uc.reg_read(c.UC_PPC_REG_MSR) | 0x2000)  # FP: floating point available
        uc.reg_write(c.UC_PPC_REG_1, self.STACK)
        self.xer_in = {}
        self.xer_out = None

    def register(self, name):
        c = self._consts()
        if self.GENERAL.match(name):
            return getattr(c, "UC_PPC_REG_" + name[1:])
        if self.FLOAT.match(name):
            return getattr(c, "UC_PPC_REG_FPR" + name[1:])
        if name in self.SPECIAL:
            return getattr(c, "UC_PPC_REG_" + self.SPECIAL[name])
        raise ValueError(f"unknown PowerPC register {name!r}")

    def write_register(self, uc, name, value):
        c = self._consts()
        field = self.FIELD.match(name)
        if field:
            shift = 28 - 4 * int(field.group(1))
            cr = uc.reg_read(c.UC_PPC_REG_CR) & ~(0xF << shift)
            uc.reg_write(c.UC_PPC_REG_CR, cr | (value & 0xF) << shift)
        elif name in self.XER_FLAGS:
            self.xer_in[name] = value & 1  # applied by `start`, through mtxer
        else:
            width = 8 if self.FLOAT.match(name) else 4
            uc.reg_write(self.register(name), value & ((1 << 8 * width) - 1))

    def read_register(self, uc, name):
        c = self._consts()
        field = self.FIELD.match(name)
        if field:
            return (uc.reg_read(c.UC_PPC_REG_CR) >> (28 - 4 * int(field.group(1)))) & 0xF
        if name in self.XER_FLAGS:
            return (self.xer_out >> self.XER_FLAGS[name]) & 1
        width = 8 if self.FLOAT.match(name) else 4
        return uc.reg_read(self.register(name)) & ((1 << 8 * width) - 1)

    def format(self, name, value):
        if self.FLOAT.match(name):  # a float register shows every byte it holds
            return f"0x{value:016x}"
        if name in self.XER_FLAGS:
            return str(value)
        return super().format(name, value)

    def start(self, uc, example, code, count):
        c = self._consts()
        borrowed = c.UC_PPC_REG_31
        uc.mem_write(self.SCRATCH, assemble_object("powerpc", "", "mtxer 31\nmfxer 31\n"))
        if self.xer_in:  # set the flags the example starts with
            saved = uc.reg_read(borrowed)
            uc.reg_write(borrowed, sum(bit << self.XER_FLAGS[name] for name, bit in self.xer_in.items()))
            uc.emu_start(self.SCRATCH, self.SCRATCH + 4, count=1)
            uc.reg_write(borrowed, saved)
        uc.emu_start(self.CODE, self.CODE + len(code), count=count)
        if any(parse_name(spec)[0] in self.XER_FLAGS for spec in example["report"]):  # read the flags it ended with
            saved = uc.reg_read(borrowed)
            uc.emu_start(self.SCRATCH + 4, self.SCRATCH + 8, count=1)
            self.xer_out = uc.reg_read(borrowed)
            uc.reg_write(borrowed, saved)


# --------------------------------------------------------------------------
# Reference evaluators. The EVM and Solana SBF have no assembler or emulator to
# lean on here, so each gets a short, independent definition of what its
# instructions do, written from the specifications (the Yellow Paper and the
# EIPs for the EVM; the version rules of the engine's SBF interpreter) and run
# on the example's own state. An entry that says what an instruction does is
# thereby checked against a second statement of the same rule.
# --------------------------------------------------------------------------

def split_program(text):
    return [part.strip() for part in re.split(r"[;\n]", text) if part.strip()]


KECCAK_ROUND_CONSTANTS = (
    0x0000000000000001, 0x0000000000008082, 0x800000000000808A, 0x8000000080008000,
    0x000000000000808B, 0x0000000080000001, 0x8000000080008081, 0x8000000000008009,
    0x000000000000008A, 0x0000000000000088, 0x0000000080008009, 0x000000008000000A,
    0x000000008000808B, 0x800000000000008B, 0x8000000000008089, 0x8000000000008003,
    0x8000000000008002, 0x8000000000000080, 0x000000000000800A, 0x800000008000000A,
    0x8000000080008081, 0x8000000000008080, 0x0000000080000001, 0x8000000080008008)
KECCAK_ROTATIONS = ((0, 36, 3, 41, 18), (1, 44, 10, 45, 2), (62, 6, 43, 15, 61),
                    (28, 55, 25, 21, 56), (27, 20, 39, 8, 14))  # [x][y]
LANE_MASK = (1 << 64) - 1


def rotate_lane(value, count):
    count %= 64
    return ((value << count) | (value >> (64 - count))) & LANE_MASK if count else value


def keccak_f(lanes):
    """Keccak-f[1600] on 25 little-endian 64-bit lanes; lane (x, y) is lanes[x + 5 * y]."""
    for constant in KECCAK_ROUND_CONSTANTS:
        columns = [lanes[x] ^ lanes[x + 5] ^ lanes[x + 10] ^ lanes[x + 15] ^ lanes[x + 20] for x in range(5)]
        spread = [columns[(x - 1) % 5] ^ rotate_lane(columns[(x + 1) % 5], 1) for x in range(5)]
        lanes = [lanes[i] ^ spread[i % 5] for i in range(25)]
        moved = [0] * 25
        for x in range(5):
            for y in range(5):
                moved[y + 5 * ((2 * x + 3 * y) % 5)] = rotate_lane(lanes[x + 5 * y], KECCAK_ROTATIONS[x][y])
        lanes = [moved[x + 5 * y] ^ (~moved[(x + 1) % 5 + 5 * y] & moved[(x + 2) % 5 + 5 * y] & LANE_MASK)
                 for y in range(5) for x in range(5)]
        lanes[0] ^= constant
    return lanes


def keccak256(data):
    """Keccak-256 as the EVM's SHA3 opcode computes it (the original padding, not NIST SHA-3's)."""
    rate = 136
    padded = bytearray(data) + b"\x01"
    padded += b"\x00" * (-len(padded) % rate)
    padded[-1] |= 0x80
    lanes = [0] * 25
    for start in range(0, len(padded), rate):
        for i in range(rate // 8):
            lanes[i] ^= int.from_bytes(padded[start + 8 * i:start + 8 * i + 8], "little")
        lanes = keccak_f(lanes)
    return b"".join(lane.to_bytes(8, "little") for lane in lanes[:4])


class EvmRunner(Runner):
    """The EVM's stack, arithmetic, comparison, bit, memory, storage and hashing
    opcodes on 256-bit words. State names: `stack[i]` (0 is the top), `[addr]:w`
    (memory, big-endian), `storage[key]`, `transient[key]`, `calldata`, and the
    mock environment names `address`, `origin`, `caller`, `callvalue`,
    `gasprice`, `coinbase`, `timestamp`, `number`, `prevrandao`, `gaslimit`,
    `chainid`, `basefee`, `blobbasefee`, `gas`, `codesize`, `slotnum`,
    `balance`, `code` and `returndata`. An opcode that
    would need a live chain (a nested call, create or account lookup) uses
    those names, or the defaults below, instead of talking to a node."""
    family = "evm"
    WORD = 1 << 256
    MASK = WORD - 1

    def __init__(self):
        # The constants above are typed by hand: a slip must not record wrong hashes.
        if keccak256(b"").hex() != "c5d2460186f7233c927e7db2dcc703c0e500b653ca82273b7bfad8045d85a470" or \
                keccak256(b"abc").hex() != "4e03657aea45a94fc7d47ba826c8d667c0d1e6e33a64a036ec44f58fa12d6c45":
            raise AssertionError("the Keccak-256 implementation does not match its known answers")

    def signed(self, value):
        return value - self.WORD if value >> 255 else value

    def divide(self, a, b, remainder):
        sa, sb = self.signed(a), self.signed(b)
        if sb == 0:
            return 0
        quotient = abs(sa) // abs(sb)
        if remainder:
            return (-(abs(sa) % abs(sb)) if sa < 0 else abs(sa) % abs(sb)) & self.MASK
        return (-quotient if (sa < 0) != (sb < 0) else quotient) & self.MASK

    def signextend(self, size, value):
        if size >= 31:
            return value
        bits = 8 * size + 8
        low = value & ((1 << bits) - 1)
        return low | (self.MASK ^ ((1 << bits) - 1)) if low >> (bits - 1) else low

    def arithmetic_shift(self, shift, value):
        negative = self.signed(value) < 0
        if shift >= 256:
            return self.MASK if negative else 0
        return (self.signed(value) >> shift) & self.MASK

    def binary(self, op, a, b):
        M = self.MASK
        table = {
            "add": lambda: (a + b) & M, "mul": lambda: (a * b) & M, "sub": lambda: (a - b) & M,
            "div": lambda: a // b if b else 0, "mod": lambda: a % b if b else 0,
            "sdiv": lambda: self.divide(a, b, False), "smod": lambda: self.divide(a, b, True),
            "exp": lambda: pow(a, b, self.WORD), "signextend": lambda: self.signextend(a, b),
            "lt": lambda: int(a < b), "gt": lambda: int(a > b), "eq": lambda: int(a == b),
            "slt": lambda: int(self.signed(a) < self.signed(b)), "sgt": lambda: int(self.signed(a) > self.signed(b)),
            "and": lambda: a & b, "or": lambda: a | b, "xor": lambda: a ^ b,
            "byte": lambda: (b >> (8 * (31 - a))) & 0xFF if a < 32 else 0,
            "shl": lambda: (b << a) & M if a < 256 else 0, "shr": lambda: b >> a if a < 256 else 0,
            "sar": lambda: self.arithmetic_shift(a, b),
        }
        return table[op]()

    def run(self, example):
        stack_slots, memory, storage, transient, calldata = {}, bytearray(), {}, {}, b""
        env = {
            "address": 0x1111, "origin": 0x2222, "caller": 0x3333, "callvalue": 0,
            "gasprice": 1, "coinbase": 0x4444, "timestamp": 1, "number": 1,
            "prevrandao": 1, "gaslimit": 0x1000000, "chainid": 1, "basefee": 1,
            "blobbasefee": 1, "gas": 0x100000, "codesize": 0, "slotnum": 1,
        }
        returndata, codebytes, balance = b"", b"", 0

        def read(address, size):
            data = bytes(memory[address:address + size])
            return data + b"\x00" * (size - len(data))

        def write(address, data):
            if not data:
                return
            if len(memory) < address + len(data):
                memory.extend(b"\x00" * (address + len(data) - len(memory)))
            memory[address:address + len(data)] = data

        for name, text in example.get("before", []):
            value = parse_value(text)
            if name.startswith("stack["):
                stack_slots[int(name[6:-1])] = value
            elif name.startswith("storage["):
                storage[parse_value(name[8:-1])] = value
            elif name.startswith("transient["):
                transient[parse_value(name[10:-1])] = value
            elif name == "calldata":
                calldata = value.to_bytes((len(text) - 2) // 2, "big")
            elif name == "returndata":
                returndata = value.to_bytes((len(text) - 2) // 2, "big")
            elif name == "code":
                codebytes = value.to_bytes((len(text) - 2) // 2, "big")
                env["codesize"] = len(codebytes)
            elif name == "balance":
                balance = value
            elif name in env:
                env[name] = value
            elif name.startswith("["):
                write(split_memory(name), value.to_bytes((len(text) - 2) // 2, "big"))
            else:
                raise ValueError(f"unknown EVM state {name!r}")
        if sorted(stack_slots) != list(range(len(stack_slots))):
            raise ValueError("the stack slots must be given from stack[0] without gaps")
        stack = [stack_slots[i] for i in range(len(stack_slots))]  # stack[0] is the top

        def pop():
            if not stack:
                raise ValueError("stack underflow")
            return stack.pop(0)

        def encoded_size(op, operand):
            match = re.fullmatch(r"push(\d+)", op)
            if match:
                return 1 + int(match.group(1))
            if op in ("dupn", "swapn", "exchange"):
                return 2
            return 1

        program, jumpdests, pc = [], set(), 0
        for text in split_program(example["asm"]):
            op, _, operand = text.partition(" ")
            op = op.lower()
            program.append((pc, op, operand))
            if op == "jumpdest":
                jumpdests.add(pc)
            pc += encoded_size(op, operand)
        program_size = pc
        by_pc = {item[0]: index for index, item in enumerate(program)}

        def jump_to(target):
            if target not in jumpdests:
                raise ValueError(f"jump target {target} is not a JUMPDEST")
            return by_pc[target]

        index, steps = 0, 0
        while index < len(program):
            steps += 1
            if steps > 4096:
                raise ValueError("EVM step limit exceeded")
            pc, op, operand = program[index]
            next_index = index + 1
            match = re.fullmatch(r"(push|dup|swap)(\d+)", op)
            if op == "stop":
                break
            if op in ("return", "revert"):
                pop()
                pop()
                break
            if op == "invalid":
                raise ValueError("invalid opcode")
            if op == "jumpdest":
                pass
            elif op == "push0":
                stack.insert(0, 0)
            elif match and match.group(1) == "push":
                size, value = int(match.group(2)), parse_value(operand)
                if not 1 <= size <= 32 or value >> (8 * size):
                    raise ValueError(f"{operand} does not fit {op}")
                stack.insert(0, value)
            elif match and match.group(1) == "dup":
                depth = int(match.group(2))
                if not 1 <= depth <= 16 or len(stack) < depth:
                    raise ValueError(f"{op} needs {depth} stack items")
                stack.insert(0, stack[depth - 1])
            elif match and match.group(1) == "swap":
                depth = int(match.group(2))
                if not 1 <= depth <= 16 or len(stack) <= depth:
                    raise ValueError(f"{op} needs {depth + 1} stack items")
                stack[0], stack[depth] = stack[depth], stack[0]
            elif op == "dupn":
                depth = parse_value(operand)
                if depth < 1 or len(stack) < depth:
                    raise ValueError(f"dupn needs {depth} stack items")
                stack.insert(0, stack[depth - 1])
            elif op == "swapn":
                depth = parse_value(operand)
                if depth < 1 or len(stack) <= depth:
                    raise ValueError(f"swapn needs {depth + 1} stack items")
                stack[0], stack[depth] = stack[depth], stack[0]
            elif op == "exchange":
                first, second = [parse_value(part) for part in operand.replace(",", " ").split()]
                if first < 1 or second <= first or len(stack) <= second:
                    raise ValueError("exchange needs two depths below the top")
                stack[first], stack[second] = stack[second], stack[first]
            elif op == "pop":
                pop()
            elif op in ("iszero", "not", "clz"):
                a = pop()
                stack.insert(0, {"iszero": int(a == 0), "not": a ^ self.MASK, "clz": 256 - a.bit_length()}[op])
            elif op in ("addmod", "mulmod"):
                a, b, n = pop(), pop(), pop()
                stack.insert(0, (a + b if op == "addmod" else a * b) % n if n else 0)
            elif op in ("add", "mul", "sub", "div", "sdiv", "mod", "smod", "exp", "signextend", "lt", "gt",
                        "slt", "sgt", "eq", "and", "or", "xor", "byte", "shl", "shr", "sar"):
                a, b = pop(), pop()
                stack.insert(0, self.binary(op, a, b))
            elif op == "sha3":
                offset, size = pop(), pop()
                stack.insert(0, int.from_bytes(keccak256(read(offset, size)), "big"))
            elif op == "mload":
                stack.insert(0, int.from_bytes(read(pop(), 32), "big"))
            elif op == "mstore":
                offset, value = pop(), pop()
                write(offset, value.to_bytes(32, "big"))
            elif op == "mstore8":
                offset, value = pop(), pop()
                write(offset, bytes([value & 0xFF]))
            elif op == "mcopy":
                destination, source, size = pop(), pop(), pop()
                write(destination, read(source, size))
            elif op == "msize":
                size = len(memory)
                stack.insert(0, (size + 31) // 32 * 32)
            elif op == "sload":
                stack.insert(0, storage.get(pop(), 0))
            elif op == "sstore":
                key, value = pop(), pop()
                storage[key] = value
            elif op == "tload":
                stack.insert(0, transient.get(pop(), 0))
            elif op == "tstore":
                key, value = pop(), pop()
                transient[key] = value
            elif op == "calldataload":
                stack.insert(0, int.from_bytes((calldata[pop():][:32]).ljust(32, b"\x00"), "big"))
            elif op == "calldatasize":
                stack.insert(0, len(calldata))
            elif op == "calldatacopy":
                dest, offset, size = pop(), pop(), pop()
                data = calldata[offset:offset + size] + b"\x00" * max(0, size - max(0, len(calldata) - offset))
                write(dest, data[:size])
            elif op == "codesize":
                stack.insert(0, env["codesize"] or program_size)
            elif op == "codecopy":
                dest, offset, size = pop(), pop(), pop()
                blob = codebytes
                data = blob[offset:offset + size] + b"\x00" * max(0, size - max(0, len(blob) - offset))
                write(dest, data[:size])
            elif op == "returndatasize":
                stack.insert(0, len(returndata))
            elif op == "returndatacopy":
                dest, offset, size = pop(), pop(), pop()
                if offset + size > len(returndata):
                    raise ValueError("returndatacopy beyond the return data")
                data = returndata[offset:offset + size] + b"\x00" * max(0, size - max(0, len(returndata) - offset))
                write(dest, data[:size])
            elif op in env:
                stack.insert(0, env[op])
            elif op == "extcodecopy":
                pop()
                dest, offset, size = pop(), pop(), pop()
                blob = codebytes or b""
                data = blob[offset:offset + size] + b"\x00" * max(0, size - max(0, len(blob) - offset))
                write(dest, data[:size])
            elif op in ("balance", "selfbalance", "extcodesize", "extcodehash"):
                if op != "selfbalance":
                    pop()
                # One mock account: `balance` and `code` describe every address.
                stack.insert(0, {"balance": balance, "selfbalance": balance,
                                 "extcodesize": len(codebytes),
                                 "extcodehash": int.from_bytes(keccak256(codebytes), "big") if codebytes else 0}[op])
            elif op == "blockhash":
                if pop() < env["number"]:
                    raise ValueError("the evaluator has no earlier block hashes")
                stack.insert(0, 0)
            elif op == "pc":
                stack.insert(0, pc)
            elif op == "jump":
                next_index = jump_to(pop())
            elif op == "jumpi":
                target, condition = pop(), pop()
                if condition:
                    next_index = jump_to(target)
            elif re.fullmatch(r"log\d", op):
                topics = int(op[3:])
                if not 0 <= topics <= 4:
                    raise ValueError(f"{op} is not a log opcode")
                pop()
                pop()
                for _ in range(topics):
                    pop()
            else:
                raise ValueError(f"the evaluator does not implement {op!r}")
            index = next_index

        result = []
        for spec in example["report"]:
            name, width = parse_name(spec)
            if name.startswith("stack["):
                index = int(name[6:-1])
                if index >= len(stack):
                    raise ValueError(f"{name} is not on the stack: it holds {len(stack)} items")
                result.append([name, f"0x{stack[index]:x}"])
            elif name.startswith("storage["):
                result.append([name, f"0x{storage.get(parse_value(name[8:-1]), 0):x}"])
            elif name.startswith("transient["):
                result.append([name, f"0x{transient.get(parse_value(name[10:-1]), 0):x}"])
            elif name.startswith("["):
                width = width or 32
                result.append([name, f"0x{int.from_bytes(read(split_memory(name), width), 'big'):0{2 * width}x}"])
            else:
                raise ValueError(f"cannot report {name!r}")
        return result


class SbfFault(Exception):
    """The program faults where the engine's interpreter would."""


class SbfRunner(Runner):
    """Solana SBF: the ALU, the memory accesses, the jumps and the internal call
    and return, with the rules of the engine's interpreter for each version.
    `mode` is the version: v1 when absent, v2 for the SIMD-0173/0174 instruction
    set, v3 or v4 for static calls and the 32-bit jumps. Syscalls need a host
    and are not modelled. `callx` uses slot addresses with a text base of 0
    and an 8-byte instruction size. State names: `r0` to `r10`, `[addr]:w`
    (little-endian memory)."""
    family = "sbf"
    MASK = (1 << 64) - 1
    NOT_V2 = {"lddw", "mul32", "mul64", "div32", "div64", "mod32", "mod64", "neg32", "neg64", "le"}
    V2_ONLY = {"hor64", "lmul32", "lmul64", "uhmul64", "shmul64", "udiv32", "udiv64", "urem32", "urem64",
               "sdiv32", "sdiv64", "srem32", "srem64"}
    ALU = re.compile(r"^(add|sub|mul|lmul|div|udiv|mod|urem|or|and|xor|lsh|rsh|arsh|neg|mov|sdiv|srem|uhmul|shmul|hor)(32|64)$")
    JUMP = re.compile(r"^(jeq|jne|jgt|jge|jlt|jle|jsgt|jsge|jslt|jsle|jset)(32)?$")
    ACCESS = re.compile(r"^(ldx|stx|st)(b|h|w|dw)$")
    WIDTHS = {"b": 1, "h": 2, "w": 4, "dw": 8}
    REGISTER = re.compile(r"^r(\d|10)$")
    MEMORY = re.compile(r"^\[(r(?:\d|10))(?:\s*([+-])\s*(0x[0-9a-fA-F]+|\d+))?\]$")
    STEP_LIMIT = 10000

    def register(self, text):
        match = self.REGISTER.match(text)
        if not match:
            raise ValueError(f"{text!r} is not an SBF register")
        return int(text[1:])

    def memory_operand(self, text):
        match = self.MEMORY.match(text)
        if not match:
            raise ValueError(f"{text!r} is not a memory operand")
        offset = int(match.group(3), 0) if match.group(3) else 0
        return self.register(match.group(1)), -offset if match.group(2) == "-" else offset

    def immediate(self, text, zero_extend=False):
        value = int(text, 0)
        if not -(1 << 31) <= value < (1 << 32):
            raise ValueError(f"{text} does not fit a 32-bit immediate")
        value &= 0xFFFFFFFF
        if not zero_extend and value >> 31:
            value |= self.MASK ^ 0xFFFFFFFF
        return value

    def signed(self, value, width):
        return value - (1 << width) if value >> (width - 1) else value

    def check_available(self, mnemonic, version):
        if mnemonic in self.V2_ONLY and version != "v2":
            raise ValueError(f"{mnemonic} exists only in SBF v2: give the example mode \"v2\"")
        if mnemonic in self.NOT_V2 and version == "v2":
            raise ValueError(f"{mnemonic} is not in SBF v2")
        jump = self.JUMP.match(mnemonic)
        if jump and jump.group(2) and version not in ("v3", "v4"):
            raise ValueError(f"{mnemonic} needs SBF v3 or later: give the example mode \"v3\"")

    def run(self, example):
        version = example.get("mode") or "v1"
        if version not in ("v0", "v1", "v2", "v3", "v4"):
            raise ValueError(f"unknown SBF version {version!r}")
        registers = [0] * 11
        memory = {}
        for name, text in example.get("before", []):
            value = parse_value(text)
            if name.startswith("["):
                address = split_memory(name)
                for i, byte in enumerate(value.to_bytes((len(text) - 2) // 2, "little")):
                    memory[address + i] = byte
            else:
                registers[self.register(name)] = value & self.MASK

        program, slots, slot = [], {}, 0
        for text in split_program(example["asm"]):
            mnemonic, _, rest = text.partition(" ")
            operands = [item.strip() for item in rest.split(",")] if rest.strip() else []
            self.check_available(mnemonic, version)
            slots[slot] = len(program)
            program.append((mnemonic, operands))
            slot += 2 if mnemonic == "lddw" else 1
        total = slot

        def load(address, size):
            if any(address + i not in memory for i in range(size)):
                raise SbfFault(f"memory at {address:#x} is not mapped: give it in the example's state")
            return int.from_bytes(bytes(memory[address + i] for i in range(size)), "little")

        def store(address, size, value):
            for i, byte in enumerate((value & ((1 << 8 * size) - 1)).to_bytes(size, "little")):
                memory[address + i] = byte

        frames, pc, steps = [], 0, 0
        while pc < total:
            steps += 1
            if steps > self.STEP_LIMIT:
                raise SbfFault("step limit exceeded")
            if pc not in slots:
                raise SbfFault("a jump landed inside an lddw")
            mnemonic, operands = program[slots[pc]]
            next_pc = pc + 1
            access, alu, jump = self.ACCESS.match(mnemonic), self.ALU.match(mnemonic), self.JUMP.match(mnemonic)
            if mnemonic == "lddw":
                registers[self.register(operands[0])] = int(operands[1], 0) & self.MASK
                next_pc = pc + 2
            elif access and access.group(1) == "ldx":
                base, offset = self.memory_operand(operands[1])
                size = self.WIDTHS[access.group(2)]
                registers[self.register(operands[0])] = load((registers[base] + offset) & self.MASK, size)
            elif access:
                base, offset = self.memory_operand(operands[0])
                size = self.WIDTHS[access.group(2)]
                if access.group(1) == "stx":
                    value = registers[self.register(operands[1])]
                else:
                    value = self.immediate(operands[1])
                store((registers[base] + offset) & self.MASK, size, value)
            elif alu:
                self.execute_alu(registers, alu.group(1), int(alu.group(2)), operands, version)
            elif mnemonic in ("le", "be"):
                dst, bits = self.register(operands[0]), int(operands[1], 0)
                if bits not in (16, 32, 64):
                    raise SbfFault("invalid endian-conversion width")
                value = registers[dst] & ((1 << bits) - 1)
                registers[dst] = int.from_bytes(value.to_bytes(bits // 8, "little"), "big") if mnemonic == "be" else value
            elif mnemonic == "ja":
                next_pc = pc + 1 + int(operands[0], 0)
            elif jump:
                width = 32 if jump.group(2) else 64
                left = registers[self.register(operands[0])]
                right = registers[self.register(operands[1])] if self.REGISTER.match(operands[1]) else self.immediate(operands[1])
                if self.taken(jump.group(1), width, left, right):
                    next_pc = pc + 1 + int(operands[2], 0)
            elif mnemonic == "call":
                if version not in ("v3", "v4"):
                    raise ValueError("an internal call by offset needs SBF v3 or later: give the example mode \"v3\"")
                frames.append((registers[6:10], registers[10], next_pc))
                next_pc = pc + 1 + int(operands[0], 0)
            elif mnemonic == "callx":
                # v2 takes the target from src; v3 and later take it from dst;
                # earlier versions take the register number from the immediate.
                if version in ("v2", "v3", "v4"):
                    target = registers[self.register(operands[0])]
                else:
                    target = registers[int(operands[0], 0)]
                frames.append((registers[6:10], registers[10], next_pc))
                slot = target // 8
                if target % 8 or slot >= total:
                    raise SbfFault("SBF indirect call target is outside program text")
                next_pc = slot
            elif mnemonic == "exit":
                if not frames:
                    break
                saved, frame_pointer, next_pc = frames.pop()
                registers[6:10], registers[10] = saved, frame_pointer
            else:
                raise ValueError(f"the evaluator does not implement {mnemonic!r}")
            if not 0 <= next_pc <= total:
                raise SbfFault("a jump left the program")
            pc = next_pc

        result = []
        for spec in example["report"]:
            name, width = parse_name(spec)
            if name.startswith("["):
                width = width or 8
                result.append([name, f"0x{load(split_memory(name), width):0{2 * width}x}"])
            else:
                result.append([name, self.format(name, registers[self.register(name)])])
        return result

    def taken(self, op, width, left, right):
        mask = (1 << width) - 1
        left, right = left & mask, right & mask
        sl, sr = self.signed(left, width), self.signed(right, width)
        return {"jeq": left == right, "jne": left != right, "jgt": left > right, "jge": left >= right,
                "jlt": left < right, "jle": left <= right, "jsgt": sl > sr, "jsge": sl >= sr,
                "jslt": sl < sr, "jsle": sl <= sr, "jset": bool(left & right)}[op]

    def execute_alu(self, registers, stem, width, operands, version):
        v2 = version == "v2"
        dst = self.register(operands[0])
        immediate_form = stem != "neg" and not self.REGISTER.match(operands[1])
        zero_immediate = v2 and stem in ("uhmul", "udiv", "urem", "hor")
        if stem == "neg":
            source = 0
        elif immediate_form:
            source = self.immediate(operands[1], zero_extend=zero_immediate)
        else:
            source = registers[self.register(operands[1])]
        left = registers[dst]
        mask = (1 << width) - 1
        a, b = left & mask, source & mask
        if stem == "mov":
            value = source
        elif stem == "hor":
            registers[dst] = left | ((source & 0xFFFFFFFF) << 32)
            return
        elif stem == "uhmul":
            registers[dst] = (left * source) >> 64
            return
        elif stem == "shmul":
            registers[dst] = ((self.signed(left, 64) * self.signed(source, 64)) >> 64) & self.MASK
            return
        elif stem in ("sdiv", "srem"):
            sa, sb = self.signed(a, width), self.signed(b, width)
            if sb == 0:
                raise SbfFault("division by zero")
            if sa == -(1 << (width - 1)) and sb == -1:
                raise SbfFault("signed division overflow")
            quotient = abs(sa) // abs(sb) * (-1 if (sa < 0) != (sb < 0) else 1)
            value = quotient if stem == "sdiv" else sa - quotient * sb
            registers[dst] = value & mask  # a 32-bit result is zero-extended
            return
        elif stem in ("add", "sub", "mul", "lmul"):
            if stem == "sub" and immediate_form and v2:
                a, b = b, a  # SIMD-0174: sub with an immediate computes imm - dst
            value = {"add": a + b, "sub": a - b, "mul": a * b, "lmul": a * b}[stem]
        elif stem in ("div", "udiv", "mod", "urem"):
            if b == 0:
                raise SbfFault("division by zero")
            value = a // b if stem in ("div", "udiv") else a % b
        elif stem in ("or", "and", "xor"):
            value = {"or": a | b, "and": a & b, "xor": a ^ b}[stem]
        elif stem == "lsh":
            value = a << (b & (width - 1))
        elif stem == "rsh":
            value = a >> (b & (width - 1))
        elif stem == "arsh":
            value = self.signed(a, width) >> (b & (width - 1))
        elif stem == "neg":
            value = -a
        else:
            raise ValueError(f"the evaluator does not implement {stem}{width}")
        value &= mask
        if width == 32:
            sign_extend = (stem == "mov" and not immediate_form and v2) or (stem in ("add", "sub", "mul", "lmul") and not v2)
            if sign_extend and value >> 31:
                value |= self.MASK ^ mask
        registers[dst] = value


RUNNERS = {}


def register_runner(runner):
    RUNNERS[runner.family] = runner


x86_runner = X86Runner()
x86_runner.native = NativeX86Runner()
register_runner(x86_runner)
register_runner(Arm64Runner())
register_runner(ArmRunner())
register_runner(MipsRunner())
register_runner(RiscvRunner())
register_runner(PpcRunner())
register_runner(EvmRunner())
register_runner(SbfRunner())
try:
    from isa_help_bytecode import RUNNERS as BYTECODE_RUNNERS
except ImportError:
    from scripts.isa_help_bytecode import RUNNERS as BYTECODE_RUNNERS
for _runner in BYTECODE_RUNNERS.values():
    register_runner(_runner)
try:
    from isa_help_cpu_run import RUNNERS as CPU_RUNNERS
except ImportError:
    from scripts.isa_help_cpu_run import RUNNERS as CPU_RUNNERS
for _runner in CPU_RUNNERS.values():
    register_runner(_runner)
try:
    from isa_help_spu_run import RUNNERS as SPU_RUNNERS
except ImportError:
    from scripts.isa_help_spu_run import RUNNERS as SPU_RUNNERS
for _runner in SPU_RUNNERS.values():
    register_runner(_runner)


def run(args):
    docs = load_documents()
    failures = changed = executed = skipped = 0
    if args.native:
        RUNNERS["x86"].force_native = True
    for family in args.family or FAMILIES:
        runner = RUNNERS.get(family)
        entries = docs[family]["entries"]
        for key, entry in entries.items():
            if args.entry and key not in args.entry:
                continue
            for index, example in enumerate(entry.get("examples", [])):
                if "report" not in example:
                    continue
                where = f"{family} {key} example {index + 1}"
                if runner is None:
                    skipped += 1
                    continue
                try:
                    produced = runner.run(example)
                except Unavailable as error:
                    print(f"skipped {where}: {error}", file=sys.stderr)
                    skipped += 1
                    continue
                except Exception as error:  # noqa: BLE001 - report which example broke
                    print(f"error: {where}: {type(error).__name__}: {error}\n  asm: {example['asm']!r}",
                          file=sys.stderr)
                    failures += 1
                    continue
                executed += 1
                if example.get("after") != produced:
                    if args.write:
                        example["after"] = produced
                        changed += 1
                    else:
                        print(f"error: {where}: recorded {example.get('after')} but the run reached {produced}",
                              file=sys.stderr)
                        failures += 1
        if args.write:
            write_document(family, docs[family])
    print(f"ran {executed} examples, {changed} recorded, {skipped} skipped, {failures} failed")
    return 1 if failures else 0


def write_document(family, doc):
    (ISA / f"{family}.json").write_text(dumps(doc), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command")
    p = sub.add_parser("check", help="validate the reference")
    p.add_argument("--final", action="store_true", help="also require recorded example results and complete opcode coverage")
    p.add_argument("--complete", action="store_true", help="require an entry for every EVM, SBF, bytecode-family and later CPU-family instruction")
    p.add_argument("--limit", type=int, default=60, help="errors to print")
    p.set_defaults(handler=check)
    p = sub.add_parser("run", help="execute the examples")
    p.add_argument("--family", action="append", choices=FAMILIES)
    p.add_argument("--entry", action="append", help="only this entry key")
    p.add_argument("--write", action="store_true", help="record the machine state each run reached")
    p.add_argument("--native", action="store_true",
                   help="run the x86 examples on the native oracle (clang + Rosetta 2) instead of Unicorn, to cross-check them")
    p.set_defaults(handler=run)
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
