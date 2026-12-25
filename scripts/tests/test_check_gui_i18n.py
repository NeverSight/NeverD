"""Regression tests for the shared Qt translation catalog reader."""
from __future__ import annotations

from pathlib import Path
import contextlib
import io
import sys
import tempfile
import unittest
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
            self.assertEqual(harness.check("Test", catalogs, "neverd", lambda: [], None, errors), 1)
            self.assertEqual(len(errors), 2, errors)
            self.assertTrue(any("neverd_de.ts: placeholder mismatch" in e for e in errors))
            self.assertTrue(any("neverd_fr.ts: placeholder mismatch" in e for e in errors))

            stderr = io.StringIO()
            with patch.object(gui, "GUI", root), patch.object(gui, "menu_entries", return_value={}), \
                 patch.object(sys, "argv", ["check_gui_i18n.py"]), contextlib.redirect_stderr(stderr):
                self.assertEqual(gui.main(), 1)
            self.assertEqual(stderr.getvalue().splitlines(), errors)


if __name__ == "__main__":
    unittest.main()
