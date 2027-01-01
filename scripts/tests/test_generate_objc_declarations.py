import unittest

from scripts.generate_objc_declarations import (
    ROWS_PER_TEXT, catalog_rows, common_encodings, declaration_lines, render)


class ObjCDeclarationCatalogTests(unittest.TestCase):
    def test_platform_disagreement_differs_from_missing_declarations(self):
        arm = {"predicate:": {"B24@0:8@16"}}
        intel = {"predicate:": {"c24@0:8@16"}}
        self.assertEqual(common_encodings(arm, intel, "predicate:"), [""])
        self.assertEqual(common_encodings(arm, {}, "predicate:"), [None])
        self.assertEqual(list(catalog_rows([arm, {}, arm, {}])), [])

    def test_variadic_declaration_vetoes_fixed_prefix_in_any_order(self):
        for encodings in ({"", "@24@0:8@16"}, {"@24@0:8@16", ""}):
            declarations = {"format:": encodings}
            self.assertEqual(common_encodings(declarations, declarations,
                                               "format:"), [""])

    def test_all_signature_alternatives_survive_deterministic_generation(self):
        arm = {"value": {"Q16@0:8", "q16@0:8"}, "item": {"@16@0:8"}}
        intel = {"value": {"q16@0:8"}, "item": {"@16@0:8"}}
        rows = list(catalog_rows([arm, arm, intel, intel]))
        self.assertEqual(rows, [
            ("item", "@16@0:8", "@16@0:8"),
            ("value", "Q16@0:8", "q16@0:8"),
            ("value", "q16@0:8", "q16@0:8"),
        ])
        reverse = dict(reversed(list(arm.items())))
        self.assertEqual(rows, list(catalog_rows([reverse, arm, intel, intel])))

    def test_rows_name_what_is_missing_and_what_is_negative(self):
        arm = {"value": {"Q16@0:8"}, "format:": {""}}
        text = render([arm, arm, {}, {}], "test", "test")
        self.assertIn(
            'OBJC_DECLARATION("format:", "", OBJC_NO_DECLARATION)\n'
            'OBJC_DECLARATION("value", "Q16@0:8", OBJC_NO_DECLARATION)\n', text)
        self.assertNotIn("OBJC_FRAMEWORK", text)

    def test_one_literal_holds_a_bounded_number_of_rows(self):
        rows = [("A", "a", f"m{index:03}", "@16@0:8", "@16@0:8")
                for index in range(2 * ROWS_PER_TEXT + 1)]
        lines = list(declaration_lines(rows))
        breaks = [index for index, line in enumerate(lines)
                  if line == "OBJC_NEXT_TEXT"]
        # The line that names the framework is not a row.
        self.assertEqual(breaks, [ROWS_PER_TEXT + 1, 2 * ROWS_PER_TEXT + 2])
        self.assertEqual(lines[0], 'OBJC_FRAMEWORK("A", "a")')
        self.assertEqual(sum(line.startswith("OBJC_FRAMEWORK")
                             for line in lines), 1)

    def test_missing_target_profile_cannot_generate_a_catalog(self):
        with self.assertRaises(ValueError):
            list(catalog_rows([{"item": {"@16@0:8"}}]))


if __name__ == "__main__":
    unittest.main()
