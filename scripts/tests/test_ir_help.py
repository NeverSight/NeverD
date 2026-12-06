"""The IR reference behind `neverd ir`: its data, its validator and its evaluator.

Run from the repository root:

    python3 -m unittest scripts.tests.test_ir_help -v

Nothing here needs the engine: the examples are reproduced by the small
reference evaluator `scripts/ir_help.py` carries, and the rest is the validator
the data must satisfy.
"""
import argparse
import contextlib
import copy
import io
import re
import unittest
import unittest.mock

import scripts.ir_help as ir_help
import scripts.isa_help as isa_help

SDK_CMAKE = ir_help.REPOSITORY / "lib" / "sdk" / "CMakeLists.txt"


def checked(**options):
    """Run `ir_help.py check` with \\p options, returning (status, stderr)."""
    arguments = argparse.Namespace(final=False, limit=60)
    for name, value in options.items():
        setattr(arguments, name, value)
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        status = ir_help.check(arguments)
    return status, err.getvalue()


def evaluated(op, before=()):
    return ir_help.evaluate({"op": op, "before": [list(pair) for pair in before]})


class ReferenceData(unittest.TestCase):
    def test_every_document_passes_the_validator(self):
        status, messages = checked()
        self.assertEqual(status, 0, messages)

    def test_every_example_has_a_recorded_result(self):
        status, messages = checked(final=True)
        self.assertEqual(status, 0, messages)

    def test_every_operation_of_the_engine_has_an_entry(self):
        entries = ir_help.load_documents()["ops"]["entries"]
        opcodes = ir_help.engine_opcodes()
        self.assertGreater(len(opcodes), 70)
        self.assertEqual(sorted(entries), sorted(set(opcodes) | set(ir_help.EXTRA_OPERATIONS)))

    def test_every_language_of_the_engine_is_documented(self):
        languages = isa_help.read_languages(isa_help.ENGINE_LANGUAGES, "NEVERD_HELP_LANGUAGE")
        self.assertEqual(len(languages), 11)
        docs = ir_help.load_documents()
        self.assertEqual(docs["common"]["languages"], languages)
        for key, entry in docs["ops"]["entries"].items():
            self.assertEqual(sorted(entry["summary"]), sorted(languages), key)
            for index, example in enumerate(entry.get("examples", [])):
                if "note" in example:
                    self.assertEqual(sorted(example["note"]), sorted(languages), f"{key} example {index + 1}")
        for key, topic in docs["common"]["topics"].items():
            self.assertEqual(sorted(topic["title"]), sorted(languages), key)

    def test_the_documents_are_in_canonical_form(self):
        for name, doc in ir_help.load_documents().items():
            on_disk = (ir_help.IR / f"{name}.json").read_text(encoding="utf-8")
            self.assertEqual(on_disk, ir_help.dumps(doc, name), name)

    def test_the_recorded_examples_are_what_the_evaluator_reaches(self):
        err = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err):
            status = ir_help.run_examples(argparse.Namespace(entry=None, write=False))
        self.assertEqual(status, 0, err.getvalue())

    def test_the_topics_the_workbench_opens_exist(self):
        """The IR windows open their level's topic where a line holds no operation."""
        topics = ir_help.load_documents()["common"]["topics"]
        for name in ("lowir", "medir"):
            self.assertIn(name, topics)

    def test_the_engine_embeds_the_documents_the_validator_reads(self):
        text = SDK_CMAKE.read_text(encoding="utf-8")
        match = re.search(r"set\(NEVERD_IR_HELP_DOCUMENTS ([^)]*)\)", text)
        self.assertIsNotNone(match)
        self.assertEqual(tuple(match.group(1).split()), ir_help.DOCUMENTS)
        self.assertIn("capi/IRHelp.cpp", text)
        self.assertIn("capi/NeverDCAPIIRHelp.cpp", text)

    def test_phi_is_a_medir_operation_only(self):
        entries = ir_help.load_documents()["ops"]["entries"]
        self.assertEqual(entries["PHI"]["levels"], ["med"])
        self.assertNotIn("PHI", ir_help.engine_opcodes())


class Validator(unittest.TestCase):
    """The validator must reject what would reach a reader as a wrong answer."""

    def setUp(self):
        self.languages = isa_help.read_languages(isa_help.ENGINE_LANGUAGES, "NEVERD_HELP_LANGUAGE")
        self.docs = ir_help.load_documents()

    def errors_of(self, common=None, ops=None):
        common = common or self.docs["common"]
        ops = ops or self.docs["ops"]
        report = isa_help.Report()
        ir_help.check_common(report, common, self.languages)
        ir_help.check_entries(report, ops, common, self.languages, True)
        ir_help.check_topics(report, common["topics"], ops["entries"], self.languages)
        return report.errors

    def broken_ops(self):
        return copy.deepcopy(self.docs["ops"])

    def broken_common(self):
        return copy.deepcopy(self.docs["common"])

    def test_the_unmodified_documents_are_clean(self):
        self.assertEqual(self.errors_of(), [])

    def test_a_missing_translation_is_an_error(self):
        ops = self.broken_ops()
        del ops["entries"]["INT_ADD"]["summary"]["ja"]
        self.assertTrue(any("missing languages" in line for line in self.errors_of(ops=ops)))

    def test_an_untranslated_text_is_an_error(self):
        ops = self.broken_ops()
        summary = ops["entries"]["INT_ADD"]["summary"]
        summary["de"] = summary["en"]
        self.assertTrue(any("identical to the English" in line for line in self.errors_of(ops=ops)))

    def test_a_text_in_the_wrong_script_is_an_error(self):
        ops = self.broken_ops()
        ops["entries"]["INT_ADD"]["summary"]["ru"] = ops["entries"]["INT_ADD"]["summary"]["en"] + "!"
        self.assertTrue(any("ru" in line for line in self.errors_of(ops=ops)))

    def test_a_lost_literal_is_an_error(self):
        ops = self.broken_ops()
        example = ops["entries"]["INT_ADD"]["examples"][1]
        self.assertIn("0", example["note"]["en"])
        example["note"]["fr"] = re.sub(r"[0-9]", "", example["note"]["fr"])
        self.assertTrue(any("lost" in line for line in self.errors_of(ops=ops)))

    def test_an_unknown_placeholder_is_an_error(self):
        ops = self.broken_ops()
        ops["entries"]["INT_ADD"]["summary"]["es"] += " {register}"
        self.assertTrue(any("unknown placeholder" in line for line in self.errors_of(ops=ops)))

    def test_a_dangling_see_is_an_error(self):
        ops = self.broken_ops()
        ops["entries"]["INT_ADD"]["see"] = ["NO_SUCH_OP"]
        self.assertTrue(any("NO_SUCH_OP" in line for line in self.errors_of(ops=ops)))

    def test_a_see_may_name_a_topic_but_not_the_entry_itself(self):
        ops = self.broken_ops()
        ops["entries"]["INT_ADD"]["see"] = ["lowir", "INT_ADD"]
        errors = self.errors_of(ops=ops)
        self.assertTrue(any("cannot refer to itself" in line for line in errors))
        self.assertFalse(any("'lowir'" in line for line in errors))

    def test_an_unknown_group_is_an_error(self):
        ops = self.broken_ops()
        ops["entries"]["INT_ADD"]["group"] = "nosuchgroup"
        self.assertTrue(any("unknown group" in line for line in self.errors_of(ops=ops)))

    def test_a_missing_entry_is_an_error(self):
        ops = self.broken_ops()
        del ops["entries"]["INT_ADD"]
        ops["order"].remove("INT_ADD")
        self.assertTrue(any("INT_ADD has no entry" in line for line in self.errors_of(ops=ops)))

    def test_an_entry_for_no_operation_is_an_error(self):
        ops = self.broken_ops()
        ops["entries"]["NOT_AN_OP"] = copy.deepcopy(ops["entries"]["INT_ADD"])
        ops["order"].append("NOT_AN_OP")
        self.assertTrue(any("NOT_AN_OP is not an operation" in line for line in self.errors_of(ops=ops)))

    def test_a_formula_must_show_every_input(self):
        ops = self.broken_ops()
        ops["entries"]["INT_ADD"]["operation"] = "{out} = {a}"
        self.assertTrue(any("does not show the input 'b'" in line for line in self.errors_of(ops=ops)))

    def test_a_formula_must_not_use_a_name_that_is_no_input(self):
        ops = self.broken_ops()
        ops["entries"]["INT_ADD"]["operation"] = "{out} = {a} + {b} + {c}"
        self.assertTrue(any("{c}" in line for line in self.errors_of(ops=ops)))

    def test_a_formula_shows_out_exactly_when_there_is_an_output(self):
        ops = self.broken_ops()
        ops["entries"]["STORE"]["operation"] = "{out} = mem[{addr}]"
        self.assertTrue(any("no output" in line for line in self.errors_of(ops=ops)))
        ops = self.broken_ops()
        ops["entries"]["LOAD"]["operation"] = "x = mem[{addr}]"
        self.assertTrue(any("does not show {out}" in line for line in self.errors_of(ops=ops)))

    def test_only_the_last_input_can_be_variadic(self):
        ops = self.broken_ops()
        ops["entries"]["CALL"]["inputs"][0]["variadic"] = True
        self.assertTrue(any("only the last input can be variadic" in line for line in self.errors_of(ops=ops)))

    def test_a_shared_text_that_does_not_exist_is_an_error(self):
        ops = self.broken_ops()
        ops["entries"]["INT_ADD"]["inputs"][0]["text"] = "no_such_operand"
        self.assertTrue(any("no_such_operand" in line for line in self.errors_of(ops=ops)))
        ops = self.broken_ops()
        ops["entries"]["INT_ADD"]["notes"] = ["no_such_note"]
        self.assertTrue(any("no_such_note" in line for line in self.errors_of(ops=ops)))

    def test_levels_are_a_subset_in_order(self):
        ops = self.broken_ops()
        ops["entries"]["INT_ADD"]["levels"] = ["med", "low"]
        self.assertTrue(any("levels must be" in line for line in self.errors_of(ops=ops)))
        ops["entries"]["INT_ADD"]["levels"] = ["high"]
        self.assertTrue(any("levels must be" in line for line in self.errors_of(ops=ops)))

    def test_an_example_must_be_of_its_own_operation(self):
        ops = self.broken_ops()
        ops["entries"]["INT_ADD"]["examples"][0]["op"] = "INT_SUB eax:4 = ecx:4 edx:4"
        self.assertTrue(any("not a INT_ADD" in line for line in self.errors_of(ops=ops)))

    def test_a_result_that_names_the_wrong_value_is_an_error(self):
        ops = self.broken_ops()
        example = ops["entries"]["INT_ADD"]["examples"][0]
        example["after"] = [["ebx", example["after"][0][1]]]
        self.assertTrue(any("after must show" in line for line in self.errors_of(ops=ops)))

    def test_a_recorded_value_that_the_evaluator_does_not_reach_fails_the_run(self):
        docs = ir_help.load_documents()
        docs["ops"]["entries"]["INT_ADD"]["examples"][0]["after"][0][1] = "0x31"
        err = io.StringIO()
        with unittest.mock.patch.object(ir_help, "load_documents", return_value=docs), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err):
            status = ir_help.run_examples(argparse.Namespace(entry=["INT_ADD"], write=False))
        self.assertEqual(status, 1)
        self.assertIn("INT_ADD example 1: recorded", err.getvalue())

    def test_an_example_that_is_not_recorded_is_an_error_in_the_final_check(self):
        ops = self.broken_ops()
        del ops["entries"]["INT_ADD"]["examples"][0]["after"]
        self.assertTrue(any("no recorded result" in line for line in self.errors_of(ops=ops)))

    def test_an_example_must_give_every_value_it_reads(self):
        ops = self.broken_ops()
        ops["entries"]["INT_ADD"]["examples"][0]["before"] = [["ecx", "0x10"]]
        self.assertTrue(any("gives no value for 'edx'" in line for line in self.errors_of(ops=ops)))

    def test_a_topic_must_not_share_its_name_with_an_operation(self):
        common = self.broken_common()
        common["topics"]["int_add"] = copy.deepcopy(common["topics"]["lowir"])
        common["topic_order"].append("int_add")
        self.assertTrue(any("must not share its name" in line for line in self.errors_of(common=common)))

    def test_a_non_object_operation_entry_is_reported(self):
        ops = self.broken_ops()
        for value in (None, [], "not an object"):
            with self.subTest(value=value):
                ops["entries"]["INT_ADD"] = value
                self.assertTrue(any("ops.json INT_ADD: an operation entry must be an object" in line
                                    for line in self.errors_of(ops=ops)))

    def test_a_non_object_topic_is_reported(self):
        common = self.broken_common()
        for value in (None, [], "not an object"):
            with self.subTest(value=value):
                common["topics"]["lowir"] = value
                self.assertTrue(any("common.json topics.lowir: a topic must be an object" in line
                                    for line in self.errors_of(common=common)))

    def test_non_string_order_members_are_reported(self):
        ops = self.broken_ops()
        ops["order"][0] = {}
        errors = self.errors_of(ops=ops)
        self.assertTrue(any("order must list every entry once" in line for line in errors))
        self.assertFalse(any("after a later group" in line for line in errors))
        for field in ("group_order", "topic_order"):
            with self.subTest(field=field):
                common = self.broken_common()
                common[field][0] = 42
                self.assertTrue(any(f"{field} must list" in line for line in self.errors_of(common=common)))

    def test_wrong_operation_field_types_are_reported(self):
        for field, value, message in (
            ("levels", ["low", {}], "levels must be"),
            ("group", [], "unknown group"),
            ("notes", 7, "notes must be a list"),
            ("examples", None, "examples must be a list"),
            ("see", [{}], "see must contain only names"),
        ):
            with self.subTest(field=field):
                ops = self.broken_ops()
                ops["entries"]["INT_ADD"][field] = value
                self.assertTrue(any(f"ops.json INT_ADD: {message}" in line
                                    for line in self.errors_of(ops=ops)))

    def test_wrong_topic_items_collection_type_is_reported(self):
        common = self.broken_common()
        common["topics"]["lowir"]["items"] = None
        self.assertTrue(any("common.json topics.lowir: items must be a list" in line
                            for line in self.errors_of(common=common)))

    def test_a_required_label_is_required(self):
        common = self.broken_common()
        del common["labels"]["instance"]
        self.assertTrue(any("labels.instance is missing" in line for line in self.errors_of(common=common)))

    def test_the_level_names_are_not_labels(self):
        """LowIR and MedIR are names of the product: the reference does not translate them."""
        labels = self.docs["common"]["labels"]
        self.assertNotIn("level_low", labels)
        self.assertNotIn("level_med", labels)


class Evaluator(unittest.TestCase):
    """What the examples show is only as good as the evaluator that records it."""

    def test_integer_arithmetic_wraps_at_the_size_of_the_output(self):
        self.assertEqual(evaluated("INT_ADD eax:4 = ecx:4 edx:4", [("ecx", "0xffffffff"), ("edx", "0x1")]),
                         [["eax", "0x0"]])
        self.assertEqual(evaluated("INT_SUB al:1 = bl:1 cl:1", [("bl", "0x0"), ("cl", "0x1")]),
                         [["al", "0xff"]])
        self.assertEqual(evaluated("INT_MULT eax:4 = ecx:4 edx:4", [("ecx", "0x10000"), ("edx", "0x10000")]),
                         [["eax", "0x0"]])

    def test_a_constant_is_written_with_its_size(self):
        self.assertEqual(evaluated("INT_ADD rsp:8 = rsp:8 0x8:8", [("rsp", "0x7fff0000")]),
                         [["rsp", "0x7fff0008"]])

    def test_widening_copies_or_extends_the_sign(self):
        self.assertEqual(evaluated("INT_ZEXT rax:8 = eax:4", [("eax", "0xffffffff")]), [["rax", "0xffffffff"]])
        self.assertEqual(evaluated("INT_SEXT rax:8 = eax:4", [("eax", "0xffffffff")]), [["rax", "0xffffffffffffffff"]])

    def test_a_comparison_gives_a_bool(self):
        self.assertEqual(evaluated("INT_LESS t0:1 = al:1 bl:1", [("al", "0x1"), ("bl", "0xff")]), [["t0", "1"]])
        self.assertEqual(evaluated("INT_SLESS t0:1 = al:1 bl:1", [("al", "0x1"), ("bl", "0xff")]), [["t0", "0"]])

    def test_memory_is_little_endian(self):
        self.assertEqual(evaluated("LOAD cl:1 = rbx:8", [("rbx", "0x1000"), ("[0x1000]:4", "0x11223344")]),
                         [["cl", "0x44"]])
        self.assertEqual(
            evaluated("STORE rbx:8 cl:1", [("rbx", "0x1000"), ("cl", "0xff"), ("[0x1000]:4", "0x11223344")]),
            [["[0x1000]:4", "0x112233ff"]])

    def test_a_branch_leaves_its_target_in_pc_when_it_is_taken(self):
        taken = evaluated("COND_BR 0x2000:8 t0:1", [("t0", "0x1"), ("pc", "0x1004")])
        skipped = evaluated("COND_BR 0x2000:8 t0:1", [("t0", "0x0"), ("pc", "0x1004")])
        self.assertEqual(taken, [["pc", "0x2000"]])
        self.assertEqual(skipped, [["pc", "0x1004"]])

    def test_floating_point_values_are_decimal_numbers(self):
        self.assertEqual(evaluated("FLOAT_ADD xmm0:4 = xmm1:4 xmm2:4", [("xmm1", "1.5"), ("xmm2", "2.25")]),
                         [["xmm0", "3.75"]])

    def test_operations_it_cannot_run_are_refused(self):
        for op in ("CALL rax:8 = 0x2000:8", "RETURN rsp:8", "NOP"):
            with self.subTest(op=op), self.assertRaises((ir_help.Unsupported, ValueError)):
                ir_help.evaluate({"op": op, "before": []})

    def test_an_op_that_is_no_row_is_an_error(self):
        for text in ("", "int_add eax:4 = ecx:4", "INT_ADD eax = ecx:4 edx:4", "INT_ADD eax:4 = ecx:x"):
            with self.subTest(text=text), self.assertRaises(ValueError):
                ir_help.parse_op(text)


if __name__ == "__main__":
    unittest.main()
