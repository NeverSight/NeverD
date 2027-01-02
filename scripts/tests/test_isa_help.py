"""The instruction reference behind `neverd isa`: its data and its validator.

Run from the repository root:

    python3 -m unittest scripts.tests.test_isa_help -v

Nothing here needs an emulator: the EVM, SBF, bytecode and later CPU examples
are reproduced by the reference evaluators, and the rest is the validator the
data must satisfy.
"""
import argparse
import contextlib
import copy
import io
import re
import struct
import unittest

import scripts.isa_help as isa_help

ENGINE = isa_help.REPOSITORY / "lib" / "sdk" / "capi" / "InstructionHelp.cpp"


def checked(**options):
    """Run `isa_help.py check` with \\p options, returning (status, stderr)."""
    arguments = argparse.Namespace(final=False, complete=False, limit=60)
    for name, value in options.items():
        setattr(arguments, name, value)
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        status = isa_help.check(arguments)
    return status, err.getvalue()


class ReferenceData(unittest.TestCase):
    def test_every_document_passes_the_validator(self):
        status, messages = checked()
        self.assertEqual(status, 0, messages)

    def test_evm_and_sbf_have_an_entry_for_every_engine_opcode(self):
        status, messages = checked(complete=True)
        self.assertEqual(status, 0, messages)

    def test_every_entry_has_an_example(self):
        docs = isa_help.load_documents()
        missing = [f"{family} {key}" for family in isa_help.FAMILIES
                   for key, entry in docs[family]["entries"].items()
                   if "alias" not in entry and not entry.get("examples")]
        self.assertEqual(missing, [])

    def test_every_language_of_the_engine_is_documented(self):
        languages = isa_help.read_languages(isa_help.ENGINE_LANGUAGES, "NEVERD_HELP_LANGUAGE")
        self.assertEqual(len(languages), 11)
        for name, doc in isa_help.load_documents().items():
            if name == "common":
                self.assertEqual(doc["languages"], languages)
                continue
            for key, entry in doc["entries"].items():
                if "alias" in entry:
                    continue
                self.assertEqual(sorted(entry["summary"]), sorted(languages), f"{name} {key}")

    def test_every_spelling_note_the_engine_writes_exists(self):
        """InstructionHelp.cpp names notes by id; each must be a modifier."""
        source = ENGINE.read_text(encoding="utf-8")
        wanted = set(re.findall(r'"((?:arm64|arm|ppc|riscv|x86|m68k|sparc|spu)\.[a-z.]+[a-z])"', source))
        # The embedded documents are included by name: x86.json.inc is no note.
        wanted = {name for name in wanted if not name.endswith(".json.inc")}
        conditions = re.search(r"Conditions\[\] = \{(.*?)\};", source, re.S)
        self.assertIsNotNone(conditions)
        for name in re.findall(r'"([a-z]+)"', conditions.group(1)):
            # hs and lo are spelled cs and cc: the engine has no note of their own.
            wanted.add("cond." + {"hs": "cs", "lo": "cc"}.get(name, name))
        wanted.update(f"mips.fmt.{fmt}" for fmt in ("s", "d", "ps", "w", "l"))
        wanted.update(f"riscv.fmt.{fmt}" for fmt in ("s", "d", "h", "q"))
        modifiers = set(isa_help.load_documents()["common"]["modifiers"])
        self.assertEqual(sorted(wanted - modifiers), [])

    def test_the_documents_are_in_canonical_form(self):
        for name, doc in isa_help.load_documents().items():
            on_disk = (isa_help.ISA / f"{name}.json").read_text(encoding="utf-8")
            self.assertEqual(on_disk, isa_help.dumps(doc), name)


class Validator(unittest.TestCase):
    """The validator must reject what would reach a reader as a wrong answer."""

    def setUp(self):
        self.languages = isa_help.read_languages(isa_help.ENGINE_LANGUAGES, "NEVERD_HELP_LANGUAGE")
        self.docs = isa_help.load_documents()
        report = isa_help.Report()
        self.groups, self.modifiers = isa_help.check_common(
            report, self.docs["common"], self.languages)
        self.assertEqual(report.errors, [])

    def errors_of(self, family, doc):
        report = isa_help.Report()
        isa_help.check_family(report, family, doc, self.groups, self.modifiers, self.languages, False)
        return report.errors

    def test_the_unmodified_family_is_clean(self):
        self.assertEqual(self.errors_of("evm", self.docs["evm"]), [])

    def test_a_missing_translation_is_an_error(self):
        broken = copy.deepcopy(self.docs["evm"])
        del broken["entries"]["add"]["summary"]["ja"]
        self.assertTrue(any("missing languages" in line for line in self.errors_of("evm", broken)))

    def test_an_untranslated_text_is_an_error(self):
        broken = copy.deepcopy(self.docs["evm"])
        summary = broken["entries"]["add"]["summary"]
        summary["de"] = summary["en"]
        self.assertTrue(any("identical to the English" in line for line in self.errors_of("evm", broken)))

    def test_a_text_in_the_wrong_script_is_an_error(self):
        broken = copy.deepcopy(self.docs["evm"])
        broken["entries"]["add"]["summary"]["ru"] = "Pops a and b and pushes a + b."
        self.assertTrue(any("ru" in line for line in self.errors_of("evm", broken)))

    def test_a_lost_literal_is_an_error(self):
        broken = copy.deepcopy(self.docs["x86"])
        summary = broken["entries"]["add"]["summary"]
        summary["fr"] = summary["fr"].replace("CF", "")
        self.assertTrue(any("lost 'CF'" in line for line in self.errors_of("x86", broken)))

    def test_english_sentences_in_a_note_of_another_script_are_an_error(self):
        broken = copy.deepcopy(self.docs["x86"])
        note = broken["entries"]["lock"]["examples"][0]["note"]
        note["zh-CN"] += " (bytes in memory order)"
        note["fr"] += " (bytes in memory order)"  # Latin scripts are not scanned: French may quote English terms
        errors = self.errors_of("x86", broken)
        self.assertTrue(any("lock example 1 note" in line and "zh-CN: English words 'bytes in memory order'" in line
                            for line in errors))
        self.assertFalse(any("fr: English words" in line for line in errors))

    def test_an_unknown_placeholder_is_an_error(self):
        broken = copy.deepcopy(self.docs["evm"])
        broken["entries"]["add"]["summary"]["es"] += " {register}"
        self.assertTrue(any("unknown placeholder" in line for line in self.errors_of("evm", broken)))

    def test_a_dangling_see_and_alias_are_errors(self):
        broken = copy.deepcopy(self.docs["evm"])
        broken["entries"]["add"]["see"] = ["nosuchopcode"]
        broken["entries"]["strange"] = {"alias": "nosuchopcode"}
        errors = self.errors_of("evm", broken)
        self.assertTrue(any("nosuchopcode" in line and "see" in line for line in errors))
        self.assertTrue(any("alias chain" in line for line in errors))

    def test_an_unknown_group_is_an_error(self):
        broken = copy.deepcopy(self.docs["evm"])
        broken["entries"]["add"]["group"] = "nosuchgroup"
        self.assertTrue(any("unknown group" in line for line in self.errors_of("evm", broken)))

    def test_a_powerpc_dot_that_records_elsewhere_than_the_group_note_says_is_an_error(self):
        """The engine writes the CR1 note for group float, CR6 for simd and CR0 for the rest."""
        broken = copy.deepcopy(self.docs["ppc"])
        entries = broken["entries"]
        self.assertEqual(entries["vcmpequd"]["group"], "simd")
        self.assertEqual(self.errors_of("ppc", broken), [])
        entries["vcmpequd"]["group"] = "compare"
        errors = self.errors_of("ppc", broken)
        self.assertTrue(any("vcmpequd" in line and "CR6" in line and "CR0" in line for line in errors), errors)
        # Spelling the dotted forms as rows of their own (they then get no generic note) is the other cure.
        for spelling in ("vcmpequd.", "vcmpequq."):
            entries[spelling] = {"alias": "vcmpequd"}
        self.assertEqual(self.errors_of("ppc", broken), [])
        # An entry that writes CR1 in group float is what the note already says.
        self.assertEqual(entries["fadd"]["group"], "float")
        entries["fadd"]["group"] = "arith"
        self.assertTrue(any("fadd" in line and "CR1" in line for line in self.errors_of("ppc", broken)))

    def test_a_prefix_entry_is_checked_like_any_other(self):
        broken = copy.deepcopy(self.docs["x86"])
        lock = broken["entries"]["lock"]
        self.assertEqual(lock["kind"], "prefix")
        del lock["tips"][0]["ja"]
        note = lock["examples"][0]["note"]
        note["de"] = note["en"]
        errors = self.errors_of("x86", broken)
        self.assertTrue(any("lock tip 1" in line and "missing languages" in line for line in errors))
        self.assertTrue(any("lock example 1 note" in line and "identical to the English" in line
                            for line in errors))


class RecordedExamples(unittest.TestCase):
    """What an entry shows as `after` is what the evaluator reaches."""

    def check_family(self, family):
        runner = isa_help.RUNNERS[family]
        entries = isa_help.load_documents()[family]["entries"]
        ran = 0
        for key, entry in entries.items():
            for index, example in enumerate(entry.get("examples", [])):
                if "report" not in example:
                    continue
                with self.subTest(family=family, entry=key, example=index + 1):
                    self.assertEqual(runner.run(example), example.get("after"), example["asm"])
                    ran += 1
        self.assertGreater(ran, 0)

    def test_evm_examples_are_reproduced(self):
        self.check_family("evm")

    def test_sbf_examples_are_reproduced(self):
        self.check_family("sbf")

    def test_bytecode_examples_are_reproduced(self):
        for family in ("jvm", "dex", "python", "lua", "luajit", "luau",
                       "luastack", "wasm", "cil"):
            self.check_family(family)

    def test_cpu_examples_are_reproduced(self):
        for family in ("avr", "m68k", "sparc", "xtensa", "spu"):
            self.check_family(family)


class LabelDetection(unittest.TestCase):
    """An example that defines a label branches, so it is assembled into an object file and linked."""

    def test_a_line_that_is_only_a_label_defines_one(self):
        for text in ("loop:\n  b loop", "  .Lend:  \nnop", "mov r0, 1\nlabel$2.x:", "a:"):
            with self.subTest(text=text):
                self.assertTrue(isa_help.defines_label(text))

    def test_an_instruction_does_not(self):
        for text in ("mov r0, 1", "ldr r0, [r1, #4]", "b loop", "vld1.8 {d0}, [r0:128]", "bl 0x10"):
            with self.subTest(text=text):
                self.assertFalse(isa_help.defines_label(text))


class ArmBranchLinking(unittest.TestCase):
    """`link_arm_branches` resolves what llvm-mc leaves as relocations against `.text`, as a linker would."""

    NOP = 0xE320F000
    TEXT = 1  # the section index of .text in the synthetic object

    @staticmethod
    def relocation(offset, kind=28, symbol=1):
        return struct.pack("<II", offset, (symbol << 8) | kind)

    @staticmethod
    def symbols(value=0, section=1):
        """The symbol table: the null symbol, then one symbol of `section` at `value` (a section symbol by default)."""
        return bytes(16) + struct.pack("<IIIBBH", 0, value, 0, 3, 0, section)

    def link(self, words, relocations, symbols=None):
        code = struct.pack(f"<{len(words)}I", *words)
        symbols = self.symbols() if symbols is None else symbols
        linked = isa_help.link_arm_branches(code, relocations, symbols, self.TEXT)
        return list(struct.unpack(f"<{len(words)}I", linked))

    def test_a_forward_call_is_resolved(self):
        # The assembler stored 3 words (target - 8): the target is byte 20, one word past the pipeline of byte 8.
        self.assertEqual(self.link([self.NOP, self.NOP, 0xEB000003, self.NOP, self.NOP], self.relocation(8)),
                         [self.NOP, self.NOP, 0xEB000001, self.NOP, self.NOP])

    def test_a_backward_call_is_resolved(self):
        # The assembler stored -2 words: the target is byte 0, so the call goes four words back.
        self.assertEqual(self.link([self.NOP, self.NOP, 0xEBFFFFFE, self.NOP], self.relocation(8)),
                         [self.NOP, self.NOP, 0xEBFFFFFC, self.NOP])

    def test_the_condition_of_the_branch_is_kept(self):
        self.assertEqual(self.link([self.NOP, self.NOP, 0x1B000003, self.NOP, self.NOP], self.relocation(8))[2], 0x1B000001)

    def test_a_symbol_that_is_not_the_section_start_adds_its_value(self):
        # A label at byte 12 (the stored -2 words are the pipeline of the bl at byte 0): the call goes one word ahead.
        self.assertEqual(self.link([0xEBFFFFFE, self.NOP, self.NOP, self.NOP], self.relocation(0), self.symbols(value=12)),
                         [0xEB000001, self.NOP, self.NOP, self.NOP])

    def test_every_branch_relocation_kind_of_a_32_bit_arm_object_is_accepted(self):
        for kind in isa_help.ARM_BRANCH_RELOCATIONS:  # PC24, CALL, JUMP24
            with self.subTest(kind=kind):
                # 3 words stored at byte 4: the target is byte 20, two words past the pipeline of byte 4.
                self.assertEqual(self.link([self.NOP, 0xEB000003, self.NOP, self.NOP], self.relocation(4, kind))[1], 0xEB000002)

    def test_code_without_relocations_is_unchanged(self):
        self.assertEqual(self.link([self.NOP, 0xEB000001], b""), [self.NOP, 0xEB000001])

    def test_any_other_relocation_is_an_error(self):
        for kind in (2, 10):  # R_ARM_ABS32, R_ARM_THM_CALL
            with self.subTest(kind=kind), self.assertRaises(ValueError):
                self.link([self.NOP, 0xEB000003], self.relocation(4, kind))

    def test_a_target_outside_text_is_an_error(self):
        with self.assertRaises(ValueError):
            self.link([self.NOP, 0xEB000003], self.relocation(4), self.symbols(section=2))


class VexRouting(unittest.TestCase):
    """Unicorn runs some VEX instructions wrongly and silently, so those examples run on the native oracle."""

    def setUp(self):
        try:
            import keystone  # noqa: F401
        except ImportError:
            self.skipTest("keystone is not installed")

    def test_vex_and_evex_examples_are_found(self):
        for asm in ("vzeroupper", "vpaddd ymm0, ymm1, ymm2", "vaddps zmm0, zmm1, zmm2",
                    "mov eax, 1\nvpxor xmm0, xmm0, xmm0", "vmovdqa ymm0, [0x1000]"):
            with self.subTest(asm=asm):
                self.assertTrue(isa_help.X86Runner.encodes_vex(asm))

    def test_legacy_examples_are_left_to_unicorn(self):
        for asm in ("add eax, ebx", "paddd xmm0, xmm1", "movaps xmm0, xmm1", "loop1:\n dec ecx\n jnz loop1"):
            with self.subTest(asm=asm):
                self.assertFalse(isa_help.X86Runner.encodes_vex(asm))


if __name__ == "__main__":
    unittest.main()
