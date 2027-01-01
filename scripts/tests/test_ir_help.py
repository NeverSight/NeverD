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
import struct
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
        self.assertTrue(any("recorded" in line for line in self.errors_of(ops=docs["ops"])))
        err = io.StringIO()
        with unittest.mock.patch.object(ir_help, "load_documents", return_value=docs), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err):
            status = ir_help.run_examples(argparse.Namespace(entry=["INT_ADD"], write=False))
        self.assertEqual(status, 1)
        self.assertIn("INT_ADD example 1: recorded", err.getvalue())

    def test_a_slice_outside_the_input_cannot_be_recorded_as_zero(self):
        entry = self.docs["ops"]["entries"]["SUBBYTES"]
        example = {"op": "SUBBYTES out:1 = 0x1234:2 0x2:4", "after": [["out", "0x0"]]}
        report = isa_help.Report()
        runnable = ir_help.check_example(report, "slice", "SUBBYTES", entry, example, self.languages, True)
        self.assertEqual(runnable, 0)
        self.assertTrue(any("SUBBYTES" in line for line in report.errors))

    def test_bad_rows_are_reported_even_when_the_output_is_also_read(self):
        entry = self.docs["ops"]["entries"]["COPY"]
        for op, before in ((1, []), ("COPY r:1 = r:1", []), ("COPY r:1 = pc:1", [["pc", "1"]])):
            with self.subTest(op=op):
                report = isa_help.Report()
                example = {"op": op, "before": before, "after": [["r", "0x1"]]}
                self.assertEqual(ir_help.check_example(report, "copy", "COPY", entry, example,
                                                       self.languages, True), 0)
                self.assertTrue(report.errors)

    def test_an_unsupported_format_is_not_a_successful_run(self):
        self.docs["ops"]["entries"]["FLOAT_INT2FLOAT"]["examples"] = [{"op": "FLOAT_INT2FLOAT r:3 = 1:4"}]
        err = io.StringIO()
        with unittest.mock.patch.object(ir_help, "load_documents", return_value=self.docs), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err):
            status = ir_help.run_examples(argparse.Namespace(entry=["FLOAT_INT2FLOAT"], write=False))
        self.assertEqual(status, 1)
        self.assertIn("skipped FLOAT_INT2FLOAT example 1", err.getvalue())

    def test_a_bad_example_cannot_record_other_results_in_the_same_run(self):
        entry = self.docs["ops"]["entries"]["COPY"]
        for bad in (None, {"op": "INT_ADD r:1 = 1:1 2:1"},
                    {"op": "COPY r:1 = x:1", "before": [["x", "1"], ["x", "2"]]},
                    {"op": "COPY r:1 = x:1"}):
            entry["examples"] = [{"op": "COPY r:1 = 1:1"}, bad]
            err = io.StringIO()
            with self.subTest(bad=bad), unittest.mock.patch.object(ir_help, "load_documents", return_value=self.docs), \
                    unittest.mock.patch.object(ir_help, "write_document") as save, \
                    contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err):
                status = ir_help.run_examples(argparse.Namespace(entry=["COPY"], write=True))
                self.assertEqual(status, 1)
                self.assertIn("COPY example 2", err.getvalue())
                save.assert_not_called()
                self.assertNotIn("after", entry["examples"][0])

    def test_a_misspelled_selection_is_not_a_successful_run(self):
        err = io.StringIO()
        with unittest.mock.patch.object(ir_help, "write_document") as save, \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err):
            status = ir_help.run_examples(argparse.Namespace(entry=["FLOAT_FAM"], write=True))
        self.assertEqual(status, 1)
        self.assertIn("FLOAT_FAM", err.getvalue())
        save.assert_not_called()

    def test_only_a_complete_selection_can_record_new_results(self):
        example = {"op": "COPY r:1 = 0x123:2"}
        self.docs["ops"]["entries"]["COPY"]["examples"] = [example]
        self.docs["ops"]["entries"]["FLOAT_INT2FLOAT"]["examples"] = [{"op": "FLOAT_INT2FLOAT r:3 = 1:4"}]
        with unittest.mock.patch.object(ir_help, "load_documents", return_value=self.docs), \
                unittest.mock.patch.object(ir_help, "write_document") as save, \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            args = argparse.Namespace(entry=["COPY", "FLOAT_INT2FLOAT"], write=True)
            self.assertEqual(ir_help.run_examples(args), 1)
            self.assertNotIn("after", example)
            save.assert_not_called()
            args.entry = ["COPY"]
            self.assertEqual(ir_help.run_examples(args), 0)
            self.assertEqual(example["after"], [["r", "0x23"]])
            save.assert_called_once_with("ops", self.docs["ops"])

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


class ScalarContracts(unittest.TestCase):
    """Check bit patterns independently of the examples generated by run --write."""

    def test_copy_extension_and_projection_boundaries(self):
        for op, expected in (
            ("COPY r:1 = 0x1234:2", "0x34"),
            ("COPY r:2 = 0x80:1", "0x80"),
            ("INT_ZEXT r:2 = 0x80:1", "0x80"),
            ("INT_SEXT r:2 = 0x7f:1", "0x7f"),
            ("INT_SEXT r:2 = 0x80:1", "0xff80"),
            ("CONCAT r:4 = 0x1234:2 0xabcd:2", "0x1234abcd"),
            ("SUBBYTES r:2 = 0x1234abcd:4 1:4", "0x34ab"),
            ("SUBBYTES r:2 = 0x1234abcd:4 2:4", "0x1234"),
        ):
            with self.subTest(op=op):
                self.assertEqual(evaluated(op), [["r", expected]])

    def test_all_byte_pairs_project_the_selected_byte(self):
        concat = ir_help.parse_op("CONCAT pair:2 = hi:1 lo:1")
        slices = [ir_help.parse_op(f"SUBBYTES r:1 = pair:2 {offset}:4") for offset in (0, 1)]
        run = ir_help.Run()
        swapped = [0, 0]
        for hi in range(256):
            for lo in range(256):
                run.values.update(hi=hi, lo=lo)
                pair = ir_help.execute(concat.opcode, concat, run)
                self.assertEqual(pair.to_bytes(2, "little"), bytes((lo, hi)))
                run.values["pair"] = pair
                for offset, op in enumerate(slices):
                    selected = ir_help.execute(op.opcode, op, run)
                    self.assertEqual(selected, (lo, hi)[offset], (hi, lo, offset))
                    swapped[offset] += selected != (hi, lo)[offset]
        # Negative control: the wrong selector escapes only on the diagonal.
        self.assertEqual(swapped, [65280, 65280])

    def test_shifts_use_the_left_width_and_the_entire_unsigned_count(self):
        for count, left, right, arithmetic in (
            (0, 0x81, 0x81, 0x81), (7, 0x80, 1, 0xff), (8, 0, 0, 0xff), (9, 0, 0, 0xff),
            (256, 0, 0, 0xff), (0xffffffffffffffff, 0, 0, 0xff),
        ):
            for op, expected in (("INT_LEFT", left), ("INT_RIGHT", right), ("INT_ASHR", arithmetic)):
                with self.subTest(op=op, count=count):
                    self.assertEqual(evaluated(f"{op} r:2 = 0x81:1 {count}:8"), [["r", hex(expected)]])
        self.assertEqual(evaluated("INT_ASHR r:1 = 0x7f:1 256:2"), [["r", "0x0"]])

    def test_carry_is_unsigned_and_both_overflows_are_signed(self):
        for a, b, carry, add, sub in ((255, 1, 1, 0, 0), (127, 1, 0, 1, 0), (128, 1, 0, 0, 1),
                                      (0, 1, 0, 0, 0), (128, 128, 1, 1, 0), (127, 255, 1, 0, 1)):
            for op, flag in (("INT_CARRY", carry), ("INT_SOVF", add), ("INT_SBOR", sub)):
                with self.subTest(a=a, b=b, op=op):
                    self.assertEqual(evaluated(f"{op} r:1 = {a}:1 {b}:1"), [["r", str(flag)]])

    def test_division_is_partial_and_signed_quotients_truncate_toward_zero(self):
        for op, value in (("INT_DIV", 83), ("INT_REM", 0), ("INT_SDIV", -2), ("INT_SREM", -1)):
            with self.subTest(op=op):
                self.assertEqual(evaluated(f"{op} r:1 = 0xf9:1 3:1"), [["r", hex(value & 255)]])
                with self.assertRaisesRegex(ValueError, "zero"):
                    evaluated(f"{op} r:1 = 1:1 0:1")
        for op in ("INT_SDIV", "INT_SREM"):
            for size in (1, 4, 8, 16):
                sign = 1 << (8 * size - 1)
                with self.subTest(op=op, size=size), self.assertRaisesRegex(ValueError, "quotient"):
                    evaluated(f"{op} r:{size} = {sign}:{size} {2 * sign - 1}:{size}")

    def test_malformed_shapes_have_no_result(self):
        for op in ("COPY 1:1", "INT_SEXT r:1 = 1:2", "INT_ZEXT r:1 = 1:1", "CONCAT r:1 = 1:1 2:1",
                   "SUBBYTES r:2 = 0x1234:2 1:4", "SUBBYTES r:1 = 0:8 0xffffffffffffffff:8",
                   "INT_SDIV r:2 = 1:1 1:1", "INT_REM r:1 = 2:1 1:2", "INT_SOVF r:1 = 0:1 0:2",
                   "INT_CARRY r:2 = 0:1 0:1", "FLOAT_EQUAL r:1 = 0:4 0:8", "FLOAT_ISNAN r:4 = 0:4",
                   "FLOAT_FMA r:4 = 0:4 0:8 0:4", "FLOAT_FMA r:8 = 0:4 0:4 0:4",
                   "FLOAT_INT2FLOAT r:1 = 0:4"):
            with self.subTest(op=op), self.assertRaises((ValueError, ir_help.Unsupported)):
                evaluated(op)

    def test_float_predicates_compare_values_not_bit_patterns(self):
        for a, b, flags in (("0x80000000", "0", "1001"), ("1", "0", "0100"), ("0", "1", "0111"),
                            ("0x7f800000", "0x7f800000", "1001"), ("0x7fc00000", "0", "0100"),
                            ("0", "0x7f800001", "0100")):
            for op, flag in zip(("EQUAL", "NOTEQUAL", "LESS", "LESSEQUAL"), flags):
                with self.subTest(op=op, a=a, b=b):
                    self.assertEqual(evaluated(f"FLOAT_{op} r:1 = {a}:4 {b}:4"), [["r", flag]])
        self.assertEqual(evaluated("FLOAT_ISNAN r:1 = 0x7f800001:4"), [["r", "1"]])

    def test_round_once_to_binary32_on_both_sides_of_a_midpoint(self):
        # The product is exactly halfway, with an odd lower significand.
        # The two integers straddle midpoints with even lower significands.
        for delta, addend, fma, signed, unsigned in (
            (-1, 0xa1800000, 0x3fc00001, 0x5e800000, 0x5f000000),
            (0, 0, 0x3fc00002, 0x5e800000, 0x5f000000),
            (1, 0x21800000, 0x3fc00002, 0x5e800001, 0x5f000001),
        ):
            for op, bits in (
                (f"FLOAT_FMA r:4 = 0x3fc00000:4 0x3f800001:4 {addend}:4", fma),
                (f"FLOAT_INT2FLOAT r:4 = {0x4000004000000000 + delta}:8", signed),
                (f"FLOAT_UINT2FLOAT r:4 = {0x8000008000000000 + delta}:8", unsigned),
            ):
                with self.subTest(op=op):
                    self.assertEqual(struct.pack(">f", float(evaluated(op)[0][1])), bits.to_bytes(4, "big"))

    def test_rounding_boundaries_and_special_values(self):
        for op, expected in (
            ("FLOAT_INT2FLOAT r:4 = 0xbfffffbfffffffff:8", 0xde800001),
            ("FLOAT_UINT2FLOAT r:4 = 0xffffffffffffffff:8", 0x5f800000),
            ("FLOAT_UINT2FLOAT r:2 = 65519:4", 0x7bff),
            ("FLOAT_UINT2FLOAT r:2 = 65520:4", 0x7c00),
            ("FLOAT_FMA r:2 = 0x3c00:2 0x3c02:2 0xbc00:2", 0x1800),
            ("FLOAT_FMA r:4 = 0x80000000:4 0x3f800000:4 0x80000000:4", 0x80000000),
            ("FLOAT_FMA r:4 = 0x3f800000:4 0x3f800000:4 0xbf800000:4", 0),
            ("FLOAT_FMA r:4 = 1:4 0x3f000000:4 0:4", 0),
            ("FLOAT_FMA r:4 = 0x80000001:4 0x3f000000:4 0:4", 0x80000000),
            ("FLOAT_FMA r:4 = 1:4 0x3f000001:4 0:4", 1),
            ("FLOAT_FMA r:4 = 1:4 0x3f000000:4 0x007fffff:4", 0x00800000),
            ("FLOAT_FMA r:8 = 0x7fefffffffffffff:8 0x4000000000000000:8 0:8", 0x7ff0000000000000),
            ("FLOAT_FMA r:8 = 0x7fefffffffffffff:8 0x4000000000000000:8 0xfff0000000000000:8",
             0xfff0000000000000),
        ):
            with self.subTest(op=op):
                parsed = ir_help.parse_op(op)
                self.assertEqual(ir_help.execute(parsed.opcode, parsed, ir_help.Run()), expected)
        self.assertEqual(evaluated("FLOAT_FMA r:4 = 0:4 0x7f800000:4 0:4"), [["r", "nan"]])

    def test_decimal_inputs_are_rounded_straight_to_the_input_format(self):
        above = "1.0000000596046447753906250001"  # just above 1 + 2**-24
        self.assertEqual(ir_help.parse_float(above, 4), 0x3f800001)
        self.assertEqual(ir_help.parse_float("-0", 4), 0x80000000)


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
