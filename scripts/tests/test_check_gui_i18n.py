"""Regression tests for the shared Qt translation catalog reader."""
from __future__ import annotations

from pathlib import Path
import contextlib
import io
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET
from unittest.mock import patch

# These validators are also used as standalone scripts.
with patch.object(sys, "path", [str(Path(__file__).resolve().parents[1]), *sys.path]):
    import check_gui_i18n as gui
    import check_harness_i18n as harness


class TranslationCatalogTests(unittest.TestCase):
    def test_missing_or_blank_context_name_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "catalog.ts"
            for name in ("", "<name/>", "<name> </name>"):
                with self.subTest(name=name):
                    path.write_text(
                        f"<TS><context>{name}<message><source>Text</source>"
                        "<translation>Text</translation></message></context></TS>",
                        encoding="utf-8")
                    with self.assertRaisesRegex(ValueError, "missing translation context name"):
                        gui.messages(path)

    def test_wrong_root_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "catalog.ts"
            path.write_text("<catalog/>", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "expected TS root element"):
                gui.messages(path)

    def test_malformed_catalog_does_not_prevent_checking_other_locales(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            locales = ("en", *(locale.replace("-", "_") for locale in gui.LOCALES))
            for locale in locales:
                name = "<name>Context</name>"
                if locale == "ar":
                    name = ""
                value = "Text" if locale != "de" else ""
                (root / f"test_{locale}.ts").write_text(
                    f'<TS language="{locale}"><context>{name}<message>'
                    f"<source>Text</source><translation>{value}</translation>"
                    "</message></context>"
                    + ("<context><name>Extra</name><message><source>Extra</source>"
                       "<translation>Extra</translation></message></context>" if locale == "ar" else "")
                    + "</TS>", encoding="utf-8")
            errors = []
            self.assertEqual(harness.check("Test", root, "test", lambda: [], None, errors), 1)
            self.assertTrue(any("test_ar.ts: missing translation context name" in e for e in errors))
            self.assertTrue(any("test_de.ts: empty translation" in e for e in errors))

    def test_terminal_can_share_only_existing_desktop_keys(self):
        def catalog(*contexts):
            return '<TS language="en">' + "".join(
                f"<context><name>{context}</name><message><source>Open</source>"
                "<translation>Open</translation></message></context>" for context in contexts) + "</TS>"

        with tempfile.TemporaryDirectory() as directory:
            tui = Path(directory) / "terminal"
            agent = Path(directory) / "agent"
            for root in (tui, agent):
                (root / "i18n").mkdir(parents=True)
            (tui / "i18n/test_en.ts").write_text(catalog("TerminalText"), encoding="utf-8")
            desktop = agent / "i18n/neverd-harness_en.ts"
            desktop.write_text(catalog("Main"), encoding="utf-8")

            def extract(command, **kwargs):
                self.assertIn("translate+=guiText", command)
                path = Path(command[command.index("-ts") + 1])
                path.write_text(catalog("TerminalText", "Main"), encoding="utf-8")
                return harness.subprocess.CompletedProcess(command, 0)

            def check():
                errors = []
                with (patch.object(harness, "HARNESS_TUI", tui), patch.object(harness, "AGENT", agent),
                      patch.object(harness, "LOCALES", ()), patch.object(harness.subprocess, "run", extract)):
                    harness.check("Terminal", tui / "i18n", "test", lambda: [], "lupdate", errors)
                return errors

            self.assertEqual(check(), [])
            desktop.write_text(catalog("DifferentContext"), encoding="utf-8")
            self.assertIn("Main", str(check()))
            desktop.write_text("<broken", encoding="utf-8")
            self.assertTrue(check())

    def test_source_extraction_failures_are_reported_without_traceback(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            catalogs = root / "i18n"
            catalogs.mkdir()
            (catalogs / "neverd_en.ts").write_text(
                '<TS language="en"><context><name>Context</name><message>'
                '<source>Text</source><translation>Text</translation>'
                '</message></context></TS>', encoding="utf-8")

            def broken_output(command, **kwargs):
                Path(command[command.index("-ts") + 1]).write_text("<broken", encoding="utf-8")
                return gui.subprocess.CompletedProcess(command, 0)

            def nonzero(command, **kwargs):
                return gui.subprocess.CompletedProcess(command, 1, stderr="extraction failed")

            cases = (
                (nonzero, "lupdate failed: extraction failed"),
                (FileNotFoundError("lupdate missing"), "lupdate missing"),
                (gui.subprocess.TimeoutExpired(["lupdate"], 1), "timed out"),
                (broken_output, "unclosed token"),
            )
            for failure, message in cases:
                with self.subTest(validator="GUI", failure=message):
                    stderr = io.StringIO()
                    with (patch.object(gui, "GUI", root), patch.object(gui, "LOCALES", ()),
                          patch.object(gui, "menu_entries", return_value={}),
                          patch.object(sys, "argv", ["check_gui_i18n.py", "--lupdate", "lupdate"]),
                          contextlib.redirect_stderr(stderr),
                          patch.object(gui.subprocess, "run", side_effect=failure)):
                        self.assertEqual(gui.main(), 1)
                    self.assertIn(message, stderr.getvalue())
                with self.subTest(validator="Harness", failure=message):
                    errors = []
                    with (patch.object(harness, "LOCALES", ()),
                          patch.object(harness.subprocess, "run", side_effect=failure)):
                        self.assertEqual(harness.check("Test", catalogs, "neverd",
                                                       lambda: [], "lupdate", errors), 1)
                    self.assertIn(message, "\n".join(errors))

    def test_valid_catalog_keeps_distinct_comment_and_plural_keys(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "catalog.ts"
            path.write_text(
                "<TS><context><name>Context</name>"
                "<message><source>Text</source><comment>A</comment><translation>A</translation></message>"
                "<message><source>Text</source><comment>B</comment><translation>B</translation></message>"
                '<message numerus="yes"><source>%n</source><translation><numerusform>%n</numerusform>'
                "</translation></message></context></TS>", encoding="utf-8")
            _, entries = gui.messages(path)
            self.assertEqual(list(entries), [
                ("Context", "Text", "A", "no"),
                ("Context", "Text", "B", "no"),
                ("Context", "%n", "", "yes"),
            ])

    def test_placeholder_order_is_irrelevant_but_multiplicity_and_type_must_match(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            catalogs = root / "i18n"
            catalogs.mkdir()
            source = "%1 %1 %L2"
            locales = ("en", *(locale.replace("-", "_") for locale in gui.LOCALES))
            for locale in locales:
                value = {"ar": "%L2 %1 %1", "de": "%L2 %1",
                         "fr": "%2 %1 %1"}.get(locale, source)
                (catalogs / f"neverd_{locale}.ts").write_text(
                    f'<TS language="{locale}"><context><name>Context</name><message>'
                    f"<source>{source}</source><translation>{value}</translation>"
                    "</message></context></TS>", encoding="utf-8")

            errors = []
            with patch.object(harness, "messages", wraps=harness.messages) as reader:
                self.assertEqual(harness.check("Test", catalogs, "neverd", lambda: [], None, errors), 1)
            self.assertEqual(reader.call_count, len(locales))
            self.assertEqual(len(errors), 2, errors)
            self.assertTrue(any("neverd_de.ts: placeholder mismatch" in e for e in errors))
            self.assertTrue(any("neverd_fr.ts: placeholder mismatch" in e for e in errors))

            stderr = io.StringIO()
            with patch.object(gui, "GUI", root), patch.object(gui, "menu_entries", return_value={}), \
                 patch.object(sys, "argv", ["check_gui_i18n.py"]), contextlib.redirect_stderr(stderr), \
                 patch.object(gui, "messages", wraps=gui.messages) as reader:
                self.assertEqual(gui.main(), 1)
            self.assertEqual(reader.call_count, len(locales))
            self.assertEqual(stderr.getvalue().splitlines(), errors)


    def test_placeholder_on_either_side_requires_matching_token(self):
        path = Path("catalog.ts")
        cases = (
            ("%1", "Text", True),
            ("Text", "%1", True),
            ("Plain source", "Plain translation", False),
            ("100%", "Percent", False),
            ("Percent", "100%", False),
        )
        for source, value, mismatch in cases:
            with self.subTest(source=source, value=value):
                errors = []
                gui.validate_entries(
                    path, {("Context", source, "", "no"):
                           ET.fromstring(f"<translation>{value}</translation>")},
                    "de", errors)
                self.assertEqual(errors, [
                    f"catalog.ts: placeholder mismatch {('Context', source)!r}"
                ] if mismatch else [])

    def test_shared_checks_keep_extra_keys_and_english_plural_policy(self):
        path = Path("catalog.ts")
        plural = ("Context", "%n item", "", "yes")
        extra = ("Context", "%1\nextra", "", "no")
        entries = {
            plural: ET.fromstring(
                "<translation><numerusform>%n items</numerusform></translation>"),
            extra: ET.fromstring("<translation>%2 extra</translation>"),
        }
        gui_errors, harness_errors = [], []
        gui.validate_entries(path, entries, "en", gui_errors)
        gui.validate_entries(path, entries, "en", harness_errors,
                             english_plurals=False)
        self.assertEqual(gui_errors, [
            "catalog.ts: English catalog differs from source ('Context', '%n item')",
            "catalog.ts: placeholder mismatch ('Context', '%1\\nextra')",
            "catalog.ts: multiline layout mismatch ('Context', '%1\\nextra')",
            "catalog.ts: English catalog differs from source ('Context', '%1\\nextra')",
        ])
        self.assertEqual(harness_errors, gui_errors[1:])

    def test_equal_but_empty_translation_is_still_rejected(self):
        errors = []
        gui.validate_entries(Path("catalog.ts"),
                             {("Context", "", "", "no"): ET.fromstring("<translation/>")},
                             "en", errors)
        self.assertEqual(errors, ["catalog.ts: empty translation ('Context', '')"])


if __name__ == "__main__":
    unittest.main()
