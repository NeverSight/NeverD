from __future__ import annotations

import ast
from pathlib import Path, PureWindowsPath
import re
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from scripts import check_docs_i18n as i18n


class _TextView:
    """Answer reads from memory, so a helper can be probed on its own."""

    def __init__(self, text: str) -> None:
        self._text = text

    def read_text(self, path: Path) -> str:
        return self._text


class _PathTextView:
    """Answer reads from path-keyed text for cross-document validation."""

    def __init__(self, texts: dict[Path, str]) -> None:
        self._texts = texts
        self._base = i18n.RepositoryView(use_index=False)

    def read_text(self, path: Path) -> str:
        if path in self._texts:
            return self._texts[path]
        return self._base.read_text(path)


class _OverlayView:
    """Overlay selected working-tree files while preserving the real matrix."""

    def __init__(self, overrides: dict[Path, str]) -> None:
        self._overrides = overrides
        self._base = i18n.RepositoryView(use_index=False)

    def read_text(self, path: Path) -> str:
        if path in self._overrides:
            return self._overrides[path]
        return self._base.read_text(path)

    def exists(self, path: Path) -> bool:
        return self._base.exists(path)


class ContributorGuideParityTests(unittest.TestCase):
    def check(self, overrides: dict[Path, str]) -> list[str]:
        errors: list[str] = []
        i18n.validate_contributing_parity(errors, _OverlayView(overrides))
        return errors

    def test_complete_contributor_matrix_is_reviewed(self) -> None:
        self.assertEqual(self.check({}), [])

    def test_source_change_requires_every_translation_to_be_reviewed(self) -> None:
        path = Path("CONTRIBUTING.md")
        text = path.read_text(encoding="utf-8") + "\nA changed contributor requirement.\n"
        errors = self.check({path: text})
        self.assertEqual(sum("contributor source revision differs" in e for e in errors),
                         len(i18n.LOCALES), errors)

    def test_a_translation_cannot_omit_policy_ownership(self) -> None:
        path = Path("docs/ja/CONTRIBUTING.md")
        text = path.read_text(encoding="utf-8")
        text = re.sub(r"<!-- i18n-section: policy -->.*?(?=<!-- i18n-section: artifacts -->)",
                      "", text, flags=re.DOTALL)
        errors = self.check({path: text})
        self.assertTrue(any("contributor section order differs" in e for e in errors), errors)

    def test_a_translation_cannot_keep_the_old_build_entry(self) -> None:
        path = Path("docs/de/CONTRIBUTING.md")
        text = path.read_text(encoding="utf-8").replace(
            "python scripts/build.py build-release --parallel",
            "cmake --build build-release --parallel", 1)
        errors = self.check({path: text})
        self.assertTrue(any("contributor examples differ in build" in e for e in errors), errors)

    def test_cpp_header_template_must_preserve_the_example_boundary(self) -> None:
        path = Path("docs/ar/CONTRIBUTING.md")
        text = path.read_text(encoding="utf-8").replace("= 65536;", "= 65537;")
        errors = self.check({path: text})
        self.assertTrue(any("contributor examples differ in headers" in e for e in errors), errors)

    def test_an_option_cannot_disappear_into_a_comment(self) -> None:
        path = Path("docs/fr/CONTRIBUTING.md")
        text = path.read_text(encoding="utf-8").replace(
            "`kRetryDelayMilliseconds`", "<!-- `kRetryDelayMilliseconds` -->")
        errors = self.check({path: text})
        self.assertTrue(any("contributor API/options missing in policy" in e for e in errors), errors)

    def test_an_owner_cannot_disappear_from_the_table(self) -> None:
        path = Path("docs/ko/CONTRIBUTING.md")
        text = path.read_text(encoding="utf-8")
        text = re.sub(r"^\| Web \|.*\n", "", text, flags=re.MULTILINE)
        errors = self.check({path: text})
        self.assertTrue(any("contributor table rows differ in policy" in e for e in errors), errors)

    def test_review_checklist_must_link_the_local_style_rules(self) -> None:
        path = Path("docs/zh-CN/CONTRIBUTING.md")
        text = path.read_text(encoding="utf-8").replace(
            "](#代码风格)", "](#不存在的章节)")
        errors = self.check({path: text})
        self.assertTrue(any("contributor link order or destinations differ in review" in e
                            for e in errors), errors)

    def test_language_selector_must_keep_every_supported_language(self) -> None:
        path = Path("docs/it/CONTRIBUTING.md")
        text = path.read_text(encoding="utf-8").replace(
            " | [العربية](../ar/CONTRIBUTING.md)", "")
        errors = self.check({path: text})
        self.assertTrue(any("contributor language selector differs" in e for e in errors), errors)


class SourcePatchDocumentationTests(unittest.TestCase):
    def setUp(self) -> None:
        original_read_text = Path.read_text

        def read_text(path, encoding=None, errors=None, **kwargs):
            # Exercise Windows' non-UTF-8 default on every host. Explicit
            # encodings still reach the real file decoder unchanged.
            if encoding is None:
                encoding = "cp1252"
            return original_read_text(path, encoding=encoding, errors=errors,
                                      **kwargs)

        default_encoding = patch.object(Path, "read_text", read_text)
        default_encoding.start()
        self.addCleanup(default_encoding.stop)

    def check(self, overrides: dict[Path, str]) -> list[str]:
        errors: list[str] = []
        view = _OverlayView(overrides)
        i18n.validate_source_patch_guides(errors, view)
        i18n.validate_synced_guide_examples(errors, view)
        return errors

    def test_complete_guide_matrix_is_reviewed(self) -> None:
        self.assertEqual(self.check({}), [])

    def test_source_change_requires_translation_review(self) -> None:
        path = Path("docs/source-patching.md")
        errors = self.check({path: path.read_text(encoding="utf-8") + "\nA changed support profile.\n"})
        self.assertTrue(any("guide revision differs" in e for e in errors), errors)

    def test_executable_example_cannot_change_a_target_address(self) -> None:
        path = Path("docs/ja/source-patching.md")
        errors = self.check({path: path.read_text(encoding="utf-8").replace("--func=0x401140", "--func=0x401141")})
        self.assertTrue(any("examples differ in compiler" in e for e in errors), errors)

    def test_target_support_cannot_be_translated_into_refusal(self) -> None:
        path = Path("docs/de/source-patching.md")
        errors = self.check({path: path.read_text(encoding="utf-8").replace("| `PE` | `CPU`", "| `PE` | `REFUSED`")})
        self.assertTrue(any("target dispositions differ" in e for e in errors), errors)

    def test_runtime_requirement_cannot_disappear_into_a_comment(self) -> None:
        path = Path("docs/ar/source-patching.md")
        text = path.read_text(encoding="utf-8").replace("`NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1`",
                                       "<!-- `NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1` -->")
        errors = self.check({path: text})
        self.assertTrue(any("contract missing in verification" in e for e in errors), errors)

    def test_architecture_must_name_the_shared_admission_owner(self) -> None:
        path = Path("docs/zh-CN/architecture.md")
        errors = self.check({path: path.read_text(encoding="utf-8").replace("validateSourcePatchTarget", "oldTarget")})
        self.assertTrue(any("validateSourcePatchTarget" in e for e in errors), errors)


class DocumentationEvidenceMatchingTests(unittest.TestCase):
    def test_numeric_counts_keep_exact_ascii_boundaries(self) -> None:
        cases = (
            ("23", "23", True),
            ("123", "23", False),
            ("230", "23", False),
            ("a23", "23", False),
            ("23Z", "23", False),
            ("a23Z and 23 checks", "23", True),
            ("中23文", "23", True),
            ("23/23", "23/23", True),
            ("a23/23b", "23/23", False),
            ("a23/23b, then 23/23", "23/23", True),
            ("1,411", "1,411", True),
            ("11,411", "1,411", False),
            ("1'411", "1'411", True),
            ("21'411", "1'411", False),
            ("41-case", "41-case", True),
            ("no numeric evidence", "23", False),
            ("", "", True),
        )
        for text, token, expected in cases:
            with self.subTest(text=text, token=token):
                self.assertEqual(i18n.token_present(text, token), expected)

    def test_evidence_checks_read_each_document_view(self) -> None:
        path = Path("evidence.md")
        for text, present in (("23 checks", True), ("a23b", False),
                              ("23 checks", True)):
            with self.subTest(text=text):
                errors: list[str] = []
                i18n.require_tokens(path, ("23",), errors, _TextView(text))
                self.assertEqual(not errors, present)

    def test_revision_claims_keep_local_boundaries_and_read_changed_text(self) -> None:
        first, second = "1" * 40, "2" * 40
        names = ("Alpha", "Beta")
        cases = (
            (f"Alpha at {first} Beta at {second}", True),
            (f"Alpha Beta at {first}", False),
            (f"Alpha\n\n{first}", False),
            (f"- Alpha\n- {first}", False),
            (f"```text\nAlpha at {first}\n```", False),
            (f"- Alpha at {second}\n\n- Alpha at {first}", False),
        )
        for text, expected in cases:
            with self.subTest(text=text):
                self.assertEqual(i18n.comparison_tool_revision_is_paired(
                    text, names[0], first, names), expected)

        correct = f"Alpha at {first} Beta at {second}"
        swapped = f"Alpha at {second} Beta at {first}"
        tools = (("A", names[0], first), ("B", names[1], second))
        for text, expected_errors in ((correct, 0), (swapped, 2), (correct, 0)):
            with self.subTest(text=text):
                errors: list[str] = []
                i18n.validate_sbf_comparison_pairs(errors, Path("evidence.md"),
                                                 text, tools)
                self.assertEqual(len(errors), expected_errors)


class EmulationDocumentationInventoryTests(unittest.TestCase):
    def test_wrapped_inventory_cannot_hide_missing_tokens(self) -> None:
        inventory = i18n.EMULATION_DOC_INVENTORY.read_text(encoding="utf-8")
        entries = list(re.finditer(
            r'NEVERD_EMULATION_DOC_TOKEN\(\s*(\w+),\s*"([^\"]+)"\s*\)',
            inventory,
        ))
        wrapped = [entry for entry in entries if "\n" in entry.group(0)]
        self.assertTrue(wrapped)
        group, token = wrapped[-1].groups()
        paths = re.findall(
            r'NEVERD_EMULATION_DOC_PATH\(\s*(\w+),\s*"([^\"]+)"\s*\)',
            inventory,
        )
        pattern = next(pattern for owner, pattern in paths
                       if owner == group and "{locale}" in pattern)
        path = Path(pattern.format(locale=i18n.LOCALES[0]))
        original = path.read_text(encoding="utf-8")
        self.assertIn(token, original)
        changed = original.replace(token, "")

        for wrap_token, wrap_path, split_token in (
            (True, False, False), (False, True, False), (True, True, False),
            (False, False, True), (True, True, True),
        ):
            with self.subTest(wrap_token=wrap_token, wrap_path=wrap_path,
                              split_token=split_token):
                token_entry = f'NEVERD_EMULATION_DOC_TOKEN({group}, "{token}")'
                path_entry = f'NEVERD_EMULATION_DOC_PATH({group}, "{pattern}")'
                if split_token:
                    middle = len(token) // 2
                    token_entry = (f'NEVERD_EMULATION_DOC_TOKEN({group}, '
                                   f'"{token[:middle]}"\n    "{token[middle:]}")')
                if wrap_token:
                    token_entry = token_entry.replace("(", "(\n    ", 1)
                if wrap_path:
                    path_entry = path_entry.replace("(", "(\n    ", 1)
                view = _OverlayView({
                    i18n.EMULATION_DOC_INVENTORY: token_entry + "\n" + path_entry,
                    path: changed,
                })
                errors: list[str] = []
                i18n.validate_matrix(errors, view)
                self.assertTrue(any(path.as_posix() in error and token in error
                                    for error in errors), errors)


class EmulationOverviewTests(unittest.TestCase):
    def test_all_translations_preserve_reviewed_sections_and_navigation(self) -> None:
        errors: list[str] = []
        i18n.validate_emulation_overview(errors, i18n.RepositoryView(use_index=False))
        self.assertEqual(errors, [])

    def test_missing_translation_is_rejected_by_the_document_matrix(self) -> None:
        path = Path("docs/ar/emulation.md")
        view = i18n.RepositoryView(use_index=False)
        exists = view.exists
        errors: list[str] = []
        with patch.object(view, "exists", side_effect=lambda p: p != path and exists(p)):
            i18n.validate_matrix(errors, view)
        self.assertTrue(any("missing localized documentation file" in error
                            and path.as_posix() in error for error in errors), errors)

    def test_source_change_requires_translation_review(self) -> None:
        path = Path("docs/emulation.md")
        changed = path.read_text(encoding="utf-8") + "\nA changed execution contract.\n"
        errors: list[str] = []
        i18n.validate_emulation_overview(errors, _OverlayView({path: changed}))
        stale = [error for error in errors if "source revision differs" in error]
        self.assertEqual(len(stale), len(i18n.LOCALES), errors)

    def test_removed_api_detail_is_rejected_in_its_own_section(self) -> None:
        path = Path("docs/zh-CN/emulation.md")
        changed = path.read_text(encoding="utf-8").replace("`RtlCaptureContext`", "capture")
        errors: list[str] = []
        i18n.validate_emulation_overview(errors, _OverlayView({path: changed}))
        self.assertTrue(any("API/options missing in caller-context" in error
                            and "RtlCaptureContext" in error for error in errors), errors)

    def test_readme_and_index_links_cannot_fall_back_to_english(self) -> None:
        for filename in ("README.md", "project.md"):
            with self.subTest(filename=filename):
                path = Path("docs/fr") / filename
                changed = path.read_text(encoding="utf-8").replace(
                    "](emulation.md)", "](../emulation.md)")
                errors: list[str] = []
                i18n.validate_emulation_overview(errors, _OverlayView({path: changed}))
                self.assertTrue(any("missing local emulation guide link" in error
                                    for error in errors), errors)

    def test_detail_links_cannot_switch_to_another_language(self) -> None:
        path = Path("docs/ja/emulation.md")
        for target in ("../cpu-execution.md", "../de/cpu-execution.md"):
            with self.subTest(target=target):
                changed = path.read_text(encoding="utf-8").replace(
                    "](cpu-execution.md)", f"]({target})")
                errors: list[str] = []
                i18n.validate_emulation_overview(errors, _OverlayView({path: changed}))
                self.assertTrue(any("body link must use the current locale" in error
                                    for error in errors), errors)

    def test_missing_language_selector_entry_is_rejected(self) -> None:
        path = Path("docs/ko/emulation.md")
        changed = path.read_text(encoding="utf-8").replace(
            " | [Français](../fr/emulation.md)", "")
        errors: list[str] = []
        i18n.validate_emulation_overview(errors, _OverlayView({path: changed}))
        self.assertTrue(any("language selector" in error for error in errors), errors)


class CondensedGuideTests(unittest.TestCase):
    def check(self, overrides: dict[Path, str]) -> list[str]:
        errors: list[str] = []
        i18n.validate_condensed_guides(errors, _OverlayView(overrides))
        return errors

    @staticmethod
    def read(path: Path) -> str:
        return path.read_text(encoding="utf-8")

    def test_every_translation_keeps_the_reviewed_commands_and_navigation(self) -> None:
        self.assertEqual(self.check({}), [])

    def test_guides_belong_to_the_document_matrix_in_every_language(self) -> None:
        for stem in i18n.CONDENSED_GUIDE_STEMS:
            paths = (Path(f"docs/{stem}.md"),
                     *(Path(f"docs/{locale}/{stem}.md") for locale in i18n.LOCALES))
            for path in paths:
                with self.subTest(path=path.as_posix()):
                    self.assertIn(path, i18n.MARKDOWN_DOCS)

    def test_missing_translation_is_rejected_by_the_document_matrix(self) -> None:
        path = Path("docs/ru/riscv-powerpc.md")
        view = i18n.RepositoryView(use_index=False)
        exists = view.exists
        errors: list[str] = []
        with patch.object(view, "exists", side_effect=lambda p: p != path and exists(p)):
            i18n.validate_matrix(errors, view)
        self.assertTrue(any("missing localized documentation file" in error
                            and path.as_posix() in error for error in errors), errors)

    def test_english_guide_must_offer_every_language(self) -> None:
        path = Path("docs/mips.md")
        changed = self.read(path).replace(" | [العربية](ar/mips.md)", "")
        errors = self.check({path: changed})
        self.assertTrue(any("language selector" in error and path.as_posix() in error
                            for error in errors), errors)

    def test_translation_selector_must_offer_every_language(self) -> None:
        path = Path("docs/ko/riscv-powerpc.md")
        changed = self.read(path).replace(" | [Français](../fr/riscv-powerpc.md)", "")
        errors = self.check({path: changed})
        self.assertTrue(any("language selector" in error and path.as_posix() in error
                            for error in errors), errors)

    def test_translation_must_link_the_english_guide_in_its_opening_note(self) -> None:
        path = Path("docs/fr/mips.md")
        text = self.read(path)
        note = next(line for line in text.splitlines() if line.startswith(">"))
        changed = text.replace(note, note.replace("](../mips.md)", "](mips.md)"))
        errors = self.check({path: changed})
        self.assertTrue(any("opening note must link the English guide" in error
                            and path.as_posix() in error for error in errors), errors)

    def test_a_required_identifier_cannot_disappear(self) -> None:
        path = Path("docs/de/riscv-powerpc.md")
        changed = self.read(path).replace("`R_PPC64_TOCSAVE`", "R_PPC64_TOCSAVE")
        errors = self.check({path: changed})
        self.assertTrue(any("missing required code token" in error
                            and "R_PPC64_TOCSAVE" in error for error in errors), errors)

    def test_a_command_cannot_drift_from_the_english_guide(self) -> None:
        path = Path("docs/ja/mips.md")
        changed = self.read(path).replace(
            "--mode=inplace -o app.inplace", "--mode=inplace -o app.patched")
        errors = self.check({path: changed})
        self.assertTrue(any("executable example differs" in error
                            and path.as_posix() in error for error in errors), errors)

    def test_a_translation_cannot_invent_an_identifier(self) -> None:
        path = Path("docs/es/mips.md")
        changed = self.read(path).replace("`EF_MIPS_ABI2`", "`EF_MIPS_ABI3`")
        errors = self.check({path: changed})
        self.assertTrue(any("code span is not in docs/mips.md" in error
                            and "EF_MIPS_ABI3" in error for error in errors), errors)

    def test_a_renamed_english_identifier_requires_every_translation_review(self) -> None:
        path = Path("docs/riscv-powerpc.md")
        changed = self.read(path).replace("R_RISCV_JUMP_SLOT", "R_RISCV_JMP_SLOT")
        errors = self.check({path: changed})
        stale = [error for error in errors
                 if "code span is not in docs/riscv-powerpc.md" in error]
        self.assertEqual(len(stale), len(i18n.LOCALES), errors)

    def test_one_translation_cannot_drop_a_section(self) -> None:
        path = Path("docs/it/mips.md")
        text = self.read(path)
        heading = next(line for line in text.splitlines() if line.startswith("### "))
        changed = text.replace(heading + "\n", "", 1)
        errors = self.check({path: changed})
        self.assertTrue(any(error.startswith(path.as_posix()) and "headings" in error
                            and "differ from the other translations" in error
                            for error in errors), errors)

    def test_one_translation_cannot_drop_a_table_row(self) -> None:
        path = Path("docs/zh-TW/riscv-powerpc.md")
        changed = re.sub(r"^\| `wide_shifts\.py` \|.*\n", "", self.read(path),
                         flags=re.MULTILINE)
        errors = self.check({path: changed})
        self.assertTrue(any(error.startswith(path.as_posix()) and "tables" in error
                            and "differ from the other translations" in error
                            for error in errors), errors)

    def test_overview_links_cannot_fall_back_to_the_english_guides(self) -> None:
        cases = (("zh-CN", "project.md", "mips"),
                 ("de", "project.md", "riscv-powerpc"),
                 ("ar", "README.md", "mips"),
                 ("de", "README.md", "gui"),
                 ("ja", "project.md", "gui"))
        for locale, filename, stem in cases:
            with self.subTest(locale=locale, filename=filename, stem=stem):
                path = Path(f"docs/{locale}/{filename}")
                changed = self.read(path).replace(f"]({stem}.md)", f"](../{stem}.md)")
                errors = self.check({path: changed})
                self.assertTrue(any(f"missing local {stem} guide link" in error
                                    and path.as_posix() in error for error in errors), errors)

    def test_a_translation_may_show_an_unaltered_excerpt_of_an_english_example(self) -> None:
        original = "one\ntwo\nthree\nfour\n"
        for sample in (original, "two\nthree\n", "four"):
            with self.subTest(sample=sample):
                self.assertTrue(i18n.is_contiguous_excerpt(sample, original))

    def test_an_excerpt_cannot_reorder_skip_or_edit_lines(self) -> None:
        original = "one\ntwo\nthree\nfour\n"
        for sample in ("two\none\n", "one\nthree\n", "two\nthreee\n", "five\n", ""):
            with self.subTest(sample=sample):
                self.assertFalse(i18n.is_contiguous_excerpt(sample, original))

    def test_an_edited_example_line_is_rejected_in_every_translation(self) -> None:
        for locale in i18n.LOCALES:
            with self.subTest(locale=locale):
                path = Path(f"docs/{locale}/gui.md")
                changed = self.read(path).replace("--kind nop --apply", "--kind nop --force")
                errors = self.check({path: changed})
                self.assertTrue(any("executable example differs" in error
                                    and path.as_posix() in error for error in errors), errors)


class LocalizedSiblingLinkTests(unittest.TestCase):
    @staticmethod
    def check(overrides: dict[Path, str], hidden: tuple[Path, ...] = ()) -> list[str]:
        view = _OverlayView(overrides)
        exists = view.exists
        errors: list[str] = []
        with patch.object(view, "exists", side_effect=lambda p: p not in hidden and exists(p)):
            documents = tuple(path for path in i18n.MARKDOWN_DOCS if view.exists(path))
            i18n.validate_localized_sibling_links(documents, errors, view)
        return errors

    @staticmethod
    def read(path: Path) -> str:
        return path.read_text(encoding="utf-8")

    def test_every_translation_links_the_translated_sibling_pages(self) -> None:
        self.assertEqual(self.check({}), [])

    def test_a_link_to_an_english_page_with_a_translation_is_rejected(self) -> None:
        path = Path("docs/ja/source-patching.md")
        changed = self.read(path).replace("](gui.md)", "](../gui.md)")
        self.assertNotEqual(changed, self.read(path))
        errors = self.check({path: changed})
        self.assertTrue(any(error.startswith(path.as_posix()) and "../gui.md" in error
                            and "docs/ja/gui.md" in error for error in errors), errors)

    def test_deep_links_and_the_english_counterpart_stay_on_the_english_page(self) -> None:
        path = Path("docs/de/testing-details.md")
        text = self.read(path)
        self.assertIn("](../darwin-emulation.md#", text)
        self.assertIn("](../testing-details.md)", text)
        self.assertEqual(self.check({}), [])

    def test_an_english_link_is_accepted_while_the_page_is_untranslated(self) -> None:
        path = Path("docs/de/README.md")
        changed = self.read(path).replace("](gui.md)", "](../gui.md)")
        self.assertNotEqual(changed, self.read(path))
        self.assertEqual(self.check({path: changed}, hidden=(Path("docs/de/gui.md"),)), [])


class RepositoryViewIndexTests(unittest.TestCase):
    def test_a_binary_asset_in_the_index_exists_without_being_decoded(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            subprocess.run(("git", "init", "-q"), cwd=root, check=True)
            asset = root / "docs" / "assets" / "workbench.jpg"
            asset.parent.mkdir(parents=True)
            asset.write_bytes(b"\xff\xd8\xff\xe0\x00\x10JFIF\x00")
            subprocess.run(("git", "add", "--", "docs/assets/workbench.jpg"),
                           cwd=root, check=True)
            with patch.object(i18n, "REPO_ROOT", root):
                view = i18n.RepositoryView(use_index=True)
                self.assertTrue(view.exists(Path("docs/assets/workbench.jpg")))
                self.assertTrue(view.exists(Path("docs/assets")))
                self.assertFalse(view.exists(Path("docs/assets/missing.jpg")))
                self.assertFalse(view.exists(Path("docs/assets/*.jpg")))


class LocalizedDocumentationMatrixTests(unittest.TestCase):
    def test_macos_guides_have_reviewed_examples_and_local_navigation(self) -> None:
        errors: list[str] = []
        i18n.validate_macos_guides(errors, i18n.RepositoryView(use_index=False))
        self.assertEqual(errors, [])

    def test_missing_macos_translation_is_rejected(self) -> None:
        path = Path("docs/ar/macos-hvf.md")
        view = i18n.RepositoryView(use_index=False)
        exists = view.exists
        read_text = view.read_text

        def read_existing(p: Path) -> str:
            if p == path:
                raise FileNotFoundError(path)
            return read_text(p)

        errors: list[str] = []
        with patch.object(view, "exists", side_effect=lambda p: p != path and exists(p)), \
                patch.object(view, "read_text", side_effect=read_existing):
            i18n.validate_matrix(errors, view)
        self.assertTrue(any("missing localized documentation file" in error
                            and path.as_posix() in error for error in errors), errors)

    def test_macos_source_change_requires_translation_review(self) -> None:
        path = Path("docs/macos-hvf.md")
        changed = path.read_text(encoding="utf-8") + "\nA changed source contract.\n"
        errors: list[str] = []
        i18n.validate_macos_guides(errors, _OverlayView({path: changed}))
        stale = [error for error in errors if "Mac guide source revision differs" in error]
        self.assertEqual(len(stale), len(i18n.LOCALES), errors)

    def test_darwin_translated_command_drift_is_rejected(self) -> None:
        path = Path("docs/ja/darwin-emulation.md")
        changed = path.read_text(encoding="utf-8").replace(
            "--require-darwin-backend hvf", "--require-darwin-backend kvm")
        errors: list[str] = []
        i18n.validate_macos_guides(errors, _OverlayView({path: changed}))
        self.assertTrue(any("executable examples differ" in error for error in errors), errors)

    def test_macos_index_cannot_fall_back_to_english(self) -> None:
        path = Path("docs/fr/README.md")
        changed = path.read_text(encoding="utf-8").replace(
            "](macos-hvf.md)", "](../macos-hvf.md)")
        errors: list[str] = []
        i18n.validate_macos_guides(errors, _OverlayView({path: changed}))
        self.assertTrue(any("missing local Mac guide link" in error for error in errors), errors)

    def test_macos_selector_must_include_every_language(self) -> None:
        path = Path("docs/ko/macos-hvf.md")
        changed = path.read_text(encoding="utf-8").replace(
            " | [Français](../fr/macos-hvf.md)", "")
        errors: list[str] = []
        i18n.validate_macos_guides(errors, _OverlayView({path: changed}))
        self.assertTrue(any("language selector" in error for error in errors), errors)

    def test_readme_links_use_repository_paths_on_windows(self) -> None:
        source = Path(__file__).with_suffix('.def').read_text(encoding='utf-8')
        base, source_slug, canonical_slug, *cases = ast.literal_eval(
            source[source.index('('):]
        )
        path = PureWindowsPath(base)
        for url, expected in cases:
            with self.subTest(url=url):
                self.assertEqual(
                    i18n.canonical_readme_url(url, path, {source_slug: canonical_slug}),
                    expected,
                )

    @staticmethod
    def _sbf_evidence_tokens() -> tuple[tuple[str, ...], tuple[str, ...]]:
        errors: list[str] = []
        view = i18n.RepositoryView(use_index=False)
        guide = i18n.sbf_guide_evidence_tokens(errors, view)
        testing = i18n.sbf_testing_evidence_tokens(errors, view)
        if errors:
            raise AssertionError(errors)
        return guide, testing

    def assert_readme_rejected(self, path: Path, changed: str, diagnostic: str) -> None:
        errors: list[str] = []
        i18n.validate_readme_parity(errors, _OverlayView({path: changed}))
        self.assertTrue(any(diagnostic in error for error in errors), errors)

    def test_readme_structure_examples_and_links_match_english(self) -> None:
        errors: list[str] = []
        i18n.validate_readme_parity(errors, i18n.RepositoryView(use_index=False))
        self.assertEqual(errors, [])

    def test_parity_reuses_each_english_section_within_a_check(self) -> None:
        view = i18n.RepositoryView(use_index=False)
        errors: list[str] = []
        expected = {
            Path("README.md"): len(i18n.readme_sections(
                view.read_text(Path("README.md")), Path("README.md"), errors)),
            Path("docs/README.md"): 1,
            Path("CONTRIBUTING.md"): len(i18n.readme_sections(
                view.read_text(Path("CONTRIBUTING.md")), Path("CONTRIBUTING.md"),
                errors, "contributor")),
        }
        with patch.object(i18n, "readme_section_signature",
                          wraps=i18n.readme_section_signature) as extract:
            i18n.validate_readme_parity(errors, view)
            i18n.validate_contributing_parity(errors, view)
        self.assertEqual(errors, [])
        paths = [call.args[1] for call in extract.call_args_list]
        for source, count in expected.items():
            with self.subTest(source=source):
                self.assertEqual(paths.count(source), count)

    def test_readme_missing_desktop_section_is_rejected(self) -> None:
        path = Path("docs/zh-CN/project.md")
        text = path.read_text(encoding="utf-8")
        start = text.index("<!-- i18n-section: desktop-workbench -->")
        end = text.index("<!-- i18n-section: cli -->", start)
        self.assert_readme_rejected(path, text[:start] + text[end:], "section order")

    def test_readme_wrong_build_directory_is_rejected(self) -> None:
        path = Path("docs/fr/project.md")
        text = path.read_text(encoding="utf-8").replace("cmake --build build", "cmake --build missing", 1)
        self.assert_readme_rejected(path, text, "examples differ")

    def test_readme_table_row_requires_the_command_in_its_section(self) -> None:
        path = Path("docs/zh-CN/project.md")
        text = path.read_text(encoding="utf-8")
        row = next(line for line in text.splitlines() if line.startswith("| `decompile --devirtualize`"))
        self.assert_readme_rejected(path, text.replace(row, ""), "table rows differ")

    def test_readme_api_hidden_in_comment_does_not_satisfy_prose(self) -> None:
        path = Path("docs/de/project.md")
        token = "`neverd_session_set_arm_function_mode()`"
        text = path.read_text(encoding="utf-8").replace(token, "<!-- " + token + " -->")
        self.assert_readme_rejected(path, text, "API/options missing")

    def test_readme_index_order_matches_english(self) -> None:
        path = Path("docs/zh-CN/README.md")
        text = path.read_text(encoding="utf-8")
        lines = text.splitlines(keepends=True)
        first = next(i for i, line in enumerate(lines) if "](architecture.md)" in line)
        second = next(i for i, line in enumerate(lines) if "](testing.md)" in line)
        lines[first], lines[second] = lines[second], lines[first]
        self.assert_readme_rejected(path, "".join(lines), "link order")

    def test_readme_body_cannot_link_another_locale(self) -> None:
        path = Path("docs/zh-CN/project.md")
        text = path.read_text(encoding="utf-8").replace("](architecture.md)", "](../ja/architecture.md)")
        self.assert_readme_rejected(path, text, "another locale")

    def test_readme_html_image_target_must_exist(self) -> None:
        path = Path("docs/zh-CN/project.md")
        text = path.read_text(encoding="utf-8").replace("../assets/neverd-logo-light.svg", "../assets/missing-logo.svg")
        self.assert_readme_rejected(path, text, "missing README HTML asset")

    def test_readme_markdown_image_target_must_exist(self) -> None:
        path = Path("docs/zh-CN/project.md")
        original = path.read_text(encoding="utf-8")
        self.assertIn("../assets/neverd-workbench.jpg", original)
        text = original.replace("../assets/neverd-workbench.jpg", "../assets/missing-workbench.jpg")
        self.assert_readme_rejected(path, text, "missing README link target")

    def test_readme_reference_link_target_must_exist(self) -> None:
        path = Path("docs/zh-CN/project.md")
        text = path.read_text(encoding="utf-8") + "\n[Details][missing]\n\n[missing]: missing-guide.md\n"
        self.assert_readme_rejected(path, text, "missing README link target")

    def test_readme_undefined_reference_link_is_rejected(self) -> None:
        path = Path("docs/zh-CN/project.md")
        self.assert_readme_rejected(path, path.read_text(encoding="utf-8") + "\n[Details][missing]\n", "link order")

    def test_readme_prose_change_requires_translation_review(self) -> None:
        path = Path("README.md")
        self.assert_readme_rejected(
            path, path.read_text(encoding="utf-8") + "\nA new public behavior is now supported.\n",
            "source revision differs",
        )

    def test_readme_section_reordering_is_rejected(self) -> None:
        path = Path("docs/ja/project.md")
        text = path.read_text(encoding="utf-8")
        start = text.index("<!-- i18n-section: desktop-workbench -->")
        end = text.index("<!-- i18n-section: cli -->", start)
        self.assert_readme_rejected(
            path, text[:start] + text[end:] + text[start:end], "section order",
        )

    def test_synced_guide_examples_match_in_their_sections(self) -> None:
        errors: list[str] = []
        i18n.validate_synced_guide_examples(errors, i18n.RepositoryView(use_index=False))
        self.assertEqual(errors, [])

    def test_architecture_plugin_exercise_preserves_the_operation(self) -> None:
        path = Path("docs/zh-CN/architecture-plugins.md")
        text = path.read_text(encoding="utf-8").replace('op("INT_SUB"', 'op("INT_ADD"')
        errors: list[str] = []
        i18n.validate_synced_guide_examples(errors, _OverlayView({path: text}))
        self.assertTrue(any("examples differ in authoring" in error for error in errors), errors)

    def test_guide_json_examples_cannot_replace_each_other(self) -> None:
        import re

        path = Path("docs/zh-CN/memory-safety.md")
        text = path.read_text(encoding="utf-8")
        examples = re.findall(r"```json\n.*?\n```", text, re.DOTALL)
        self.assertEqual(len(examples), 2)
        errors: list[str] = []
        i18n.validate_synced_guide_examples(
            errors, _OverlayView({path: text.replace(examples[1], examples[0])}),
        )
        self.assertTrue(any("examples differ in finding-schema" in error for error in errors), errors)

    def test_guide_contract_cannot_be_hidden_in_comment(self) -> None:
        path = Path("docs/zh-TW/memory-safety.md")
        text = path.read_text(encoding="utf-8").replace(
            "`neverd_session_sanitize`", "<!-- `neverd_session_sanitize` -->",
        )
        errors: list[str] = []
        i18n.validate_synced_guide_examples(errors, _OverlayView({path: text}))
        self.assertTrue(any("contract missing in strict-publication" in error for error in errors), errors)

    def test_every_public_document_family_is_registered(self) -> None:
        self.assertEqual(
            set(i18n.ENGLISH_DOCS),
            {
                Path("README.md"),
                Path("CONTRIBUTING.md"),
                Path("ATTRIBUTION.md"),
                Path("docs/README.md"),
                Path("docs/architecture.md"),
                Path("docs/memory-safety.md"),
                Path("docs/plugins.md"),
                Path("docs/python-plugins.md"),
                Path("docs/source-patching.md"),
                Path("docs/roadmap.md"),
                Path("docs/testing.md"),
                Path("docs/emulation.md"),
                Path("docs/cpu-execution.md"),
                Path("docs/process-emulation.md"),
                Path("docs/unpack.md"),
                Path("docs/solver.md"),
                Path("docs/windows-exception-reconstruction.md"),
                Path("docs/evm.md"),
                Path("docs/sbf.md"),
                Path("docs/android.md"),
                Path("docs/ios.md"),
                Path("docs/driver-emulation.md"),
                Path("docs/interpreter-recovery.md"),
                Path("docs/mobile.md"),
                Path("docs/macos-hvf.md"),
                Path("docs/darwin-emulation.md"),
            },
        )

    def test_cpu_process_and_solver_guides_are_in_every_localized_matrix(self) -> None:
        for stem in ("emulation", "cpu-execution", "process-emulation", "solver", "unpack", "source-patching"):
            self.assertIn(Path(f"docs/{stem}.md"), i18n.ENGLISH_DOCS)
            for locale in i18n.LOCALES:
                self.assertIn(Path(f"docs/{locale}/{stem}.md"), i18n.localized_paths(locale))

    def test_language_selector_requires_exact_localized_self_link(self) -> None:
        path = Path("docs/ar/cpu-execution.md")
        original = i18n.RepositoryView(use_index=False).read_text(path)
        changed = original.replace("](cpu-execution.md)", "](../ar/cpu-execution.md)", 1)
        self.assertNotEqual(original, changed)
        errors: list[str] = []
        i18n.validate_language_selector(
            path, "cpu-execution", "ar", errors, _OverlayView({path: changed})
        )
        self.assertTrue(any("cpu-execution.md" in error for error in errors), errors)

    def test_driver_guide_rejects_changed_executable_example(self) -> None:
        path = Path("docs/zh-CN/driver-emulation.md")
        original = i18n.RepositoryView(use_index=False).read_text(path)
        errors: list[str] = []
        changed = original.replace('"output_size": 4', '"output_size": 8')
        i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
        self.assertTrue(any("driver examples differ" in error for error in errors), errors)

    def test_driver_guide_tracks_supported_export_inventory(self) -> None:
        path = Path("docs/de/driver-emulation.md")
        original = i18n.RepositoryView(use_index=False).read_text(path)
        for symbol in (
            "IoGetCurrentIrpStackLocation",
            "ZwQueryValueKey",
            "IoAllocateWorkItem",
            "IoQueueWorkItem",
            "IoFreeWorkItem",
            "IoMarkIrpPending",
            "KeInitializeDpc",
            "KeSetTimerEx",
            "KeSetEvent",
            "KeWaitForSingleObject",
            "KeDelayExecutionThread",
            "WdfDriverCreate",
            "WdfObjectAllocateContext",
            "WdfRequestMarkCancelable",
            "WdfRequestMarkCancelableEx",
            "WdfDeviceInitSetIoInCallerContextCallback", "WdfDeviceEnqueueRequest",
            "WdfRequestRetrieveUnsafeUserInputBuffer",
            "WdfRequestRetrieveUnsafeUserOutputBuffer",
            "WdfRequestProbeAndLockUserBufferForRead",
            "WdfRequestProbeAndLockUserBufferForWrite", "WdfMemoryGetBuffer",
            "WdfRequestRetrieveInputWdmMdl",
            "WdfRequestRetrieveOutputWdmMdl",
            "WdfRequestGetInformation",
            "WdfRequestSetInformation",
            "WdfRequestGetFileObject",
            "WdfRequestGetIoQueue",
            "WdfRequestWdmGetIrp",
            "WdfRequestUnmarkCancelable",
            "WdfRequestIsCanceled",
            "WdfVersionBind",
            "WdfVersionUnbind",
        ):
            with self.subTest(symbol=symbol):
                errors: list[str] = []
                changed = original.replace(f"`{symbol}`", "`UnknownAPI`")
                i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
                self.assertTrue(any(symbol in error for error in errors), errors)

    def test_driver_guide_tracks_new_dispatcher_exports_from_source(self) -> None:
        path = Path("lib/emulation/os/windows/kernel/KernelDispatcherAPIs.def")
        original = i18n.RepositoryView(use_index=False).read_text(path)
        changed = original + "\nNEVERD_KERNEL_DISPATCHER_API(KeFutureDispatcherAPI, 1)\n"
        errors: list[str] = []
        i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
        self.assertTrue(any("KeFutureDispatcherAPI" in error for error in errors), errors)

    def test_driver_guide_requires_concrete_dispatcher_limits(self) -> None:
        path = Path("docs/ja/driver-emulation.md")
        original = i18n.RepositoryView(use_index=False).read_text(path)
        for token in ("DISPATCH_LEVEL", "KernelMode", "Executive", "CPU0",
                      "Increment=0", "Wait=FALSE"):
            with self.subTest(token=token):
                errors: list[str] = []
                changed = original.replace(token, "RemovedContract")
                i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
                self.assertTrue(any(token in error for error in errors), errors)

    def test_driver_guide_tracks_modeled_framework_inventories(self) -> None:
        view = i18n.RepositoryView(use_index=False)
        for inventory, macro in (
            ("KernelFrameworkAPIs.def", "NEVERD_FRAMEWORK_API"),
            ("KernelFrameworkLoaderAPIs.def", "NEVERD_FRAMEWORK_LOADER_API"),
        ):
            with self.subTest(inventory=inventory):
                path = Path("lib/emulation/os/windows/kernel") / inventory
                changed = view.read_text(path) + f"\n{macro}(WdfFutureModel, 1)\n"
                errors: list[str] = []
                i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
                self.assertTrue(any("WdfFutureModel" in error for error in errors), errors)

        path = Path("lib/emulation/os/windows/kernel/KernelFrameworkFunctions.def")
        changed = view.read_text(path) + "\nNEVERD_FRAMEWORK_FUNCTION(WdfUnmodeledIdentity, 459)\n"
        errors = []
        i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
        self.assertFalse(any("WdfUnmodeledIdentity" in error for error in errors), errors)

    def test_driver_framework_inventory_cannot_use_mentions_elsewhere(self) -> None:
        path = Path("docs/de/driver-emulation.md")
        original = i18n.RepositoryView(use_index=False).read_text(path)
        inventory = next(
            paragraph for paragraph in original.split("\n\n")
            if "`" in paragraph and paragraph.split("`")[1] == "WdfDriverCreate"
        )
        symbol = "WdfDeviceConfigureRequestDispatching"
        self.assertIn(f"`{symbol}`", inventory)
        changed = original.replace(inventory, inventory.replace(f"`{symbol}`", "", 1))
        self.assertIn(f"`{symbol}`", changed)
        errors: list[str] = []
        i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
        self.assertTrue(
            any(f"KMDF API inventory missing '{symbol}'" in error for error in errors),
            errors,
        )

    def test_driver_framework_inventory_rejects_unmodeled_entries(self) -> None:
        path = Path("docs/ja/driver-emulation.md")
        original = i18n.RepositoryView(use_index=False).read_text(path)
        changed = original.replace(
            "`WdfDriverCreate`,", "`WdfDriverCreate`, `WdfUnmodeledIdentity`,", 1
        )
        errors: list[str] = []
        i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
        self.assertTrue(
            any("KMDF API inventory has unmodeled 'WdfUnmodeledIdentity'" in error
                for error in errors),
            errors,
        )

    def test_driver_caller_context_requires_its_routing_contract(self) -> None:
        path = Path("docs/zh-TW/driver-emulation.md")
        original = i18n.RepositoryView(use_index=False).read_text(path)
        paragraph = next(
            part for part in original.split("\n\n")
            if "`WdfDeviceInitSetIoInCallerContextCallback`" in part
            and "`WdfRequestRetrieveUnsafeUserInputBuffer`" in part
            and "`WdfDriverCreate`" not in part
        )
        symbol = "WdfDeviceConfigureRequestDispatching"
        self.assertIn(f"`{symbol}`", paragraph)
        changed = original.replace(paragraph, paragraph.replace(f"`{symbol}`", ""))
        self.assertIn(f"`{symbol}`", changed)
        errors: list[str] = []
        i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
        self.assertTrue(
            any(f"caller-context routing paragraph missing '{symbol}'" in error
                for error in errors),
            errors,
        )

    def test_driver_guide_requires_framework_and_guard_limits(self) -> None:
        path = Path("docs/zh-TW/driver-emulation.md")
        view = i18n.RepositoryView(use_index=False)
        original = view.read_text(path)
        for token in ("KMDF 1.33", "CFG", "XFG", "NEVERD_KMDF_FIXTURE",
                      "NEVERD_KMDF_CFG_FIXTURE", "NEVERD_KMDF_CONTROL_FIXTURE",
                      "NEVERD_KMDF_CONTROL_CFG_FIXTURE", "WDF_IO_QUEUE_CONFIG", "WdfIoQueueGetState",
                      "WdfIoQueueStop", "WdfIoQueueStopSynchronously", "WdfIoQueueStart",
                      "WdfIoQueueDrain", "WdfIoQueueDrainSynchronously",
                      "WdfIoQueuePurge", "WdfIoQueuePurgeSynchronously",
                      "WdfIoQueueStopAndPurge",
                      "WdfIoQueueStopAndPurgeSynchronously",
                      "NEVERD_WDM_STACK_FIXTURE", "NEVERD_WDM_STACK_CFG_FIXTURE",
                      "IoCopyCurrentIrpStackLocationToNext",
                      "IoSkipCurrentIrpStackLocation", "IoSetCompletionRoutine",
                      "STATUS_MORE_PROCESSING_REQUIRED", "FILE_OBJECT.DeviceObject",
                      "ReferenceCount",
                      "WDF_REQUEST_PARAMETERS", "D:P(A;;GA;;;WD)",
                      "cancel_after_100ns", "cancel_requested_at_100ns",
                      "STATUS_CANCELLED", i18n.driver_report_profile(view),
                      "WdfIoQueuePnpHeld", "WdfUseDefault",
                      "EvtIoStop", "EvtIoResume", "WdfRequestStopAcknowledge",
                      "CM_PARTIAL_RESOURCE_DESCRIPTOR", "MmMapIoSpace",
                      "EvtIoCanceledOnQueue",
                      "WdfIoQueueReadyNotify",
                      "WdfIoQueueFindRequest", "WdfIoQueueRetrieveFoundRequest",
                      "defer_callback_drain",
                      "asynchronous_file",
                      "IoSetCancelRoutine", "IoAcquireCancelSpinLock",
                      "IoReleaseCancelSpinLock", "IoCancelIrp",
                      "user_input_access", "user_output_access",
                      "user_unmap_after_dispatch", "requestor_process_id",
                      "requestor_exit_after_dispatch",
                      "IoGetRequestorProcessId", "IoGetRequestorProcess",
                      "IoGetCurrentProcess", "PsGetProcessId",
                      "PsGetCurrentProcessId", "KeStackAttachProcess",
                      "KeUnstackDetachProcess", "KAPC_STATE",
                      "KeInitializeSpinLock", "KeAcquireSpinLockRaiseToDpc",
                      "KeReleaseSpinLock", "KeAcquireSpinLockAtDpcLevel",
                      "KeReleaseSpinLockFromDpcLevel",
                      "KeTryToAcquireSpinLockAtDpcLevel",
                      "KeInitializeSemaphore", "KeReleaseSemaphore",
                      "KeReadStateSemaphore", "STATUS_SEMAPHORE_LIMIT_EXCEEDED",
                      "KeInitializeMutex", "KeReleaseMutex", "KeReadStateMutex",
                      "STATUS_MUTANT_NOT_OWNED",
                      "PsCreateSystemThread", "PsTerminateSystemThread",
                      "ObReferenceObjectByHandle", "ObfDereferenceObject",
                      "KeEnterCriticalRegion", "KeLeaveCriticalRegion",
                      "KeEnterGuardedRegion", "KeLeaveGuardedRegion",
                      "KeAreApcsDisabled", "KeAreAllApcsDisabled",
                      "KfRaiseIrql", "KeLowerIrql",
                      "no_access", "configuration.user_page_access",
                      "IRP.UserBuffer",
                      "STATUS_INTERNAL_ERROR", "WdfSynchronizationScopeNone",
                      "ByteCount"):
            with self.subTest(token=token):
                errors: list[str] = []
                changed = original.replace(token, "RemovedContract")
                i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
                self.assertTrue(any(token in error for error in errors), errors)

    def test_driver_guide_requires_localized_testing_entry(self) -> None:
        path = Path("docs/fr/testing.md")
        original = i18n.RepositoryView(use_index=False).read_text(path)
        errors: list[str] = []
        changed = original.replace("NeverDDriverEmulationPublicTests", "MissingPublicSuite")
        i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
        self.assertTrue(any("NeverDDriverEmulationPublicTests" in error for error in errors), errors)

    def test_driver_resources_contract_and_evidence_remain_localized(self) -> None:
        for file, tokens in (
            ("driver-emulation.md", ("register_bank", "raw_start", "translated_start",
                                      "DriverResources.h", "CM_RESOURCE_LIST",
                                      "MmMapIoSpace", "MmMapIoSpaceEx", "MmUnmapIoSpace",
                                      "driver-register-bank-scenario.json")),
            ("architecture-details.md", ("DriverResources.def", "KernelMMIO",
                                 "KernelModelResources", "UnicornBackend")),
            ("testing-details.md", ("DriverResourceScenarioTests.cpp", "KernelMMIOTests.cpp",
                            "KernelMMIOFailureTests.cpp",
                            "KernelResourceBridgeTests.cpp", "UnicornMMIOTests.cpp",
                            "DriverWDMResourceTests.cpp", "NEVERD_WDM_RESOURCE_FIXTURE",
                            "NEVERD_WDM_RESOURCE_CFG_FIXTURE")),
        ):
            path = Path("docs/zh-CN") / file
            original = i18n.RepositoryView(use_index=False).read_text(path)
            for token in tokens:
                with self.subTest(file=file, token=token):
                    errors: list[str] = []
                    changed = original.replace(token, "RemovedResourceContract")
                    i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
                    self.assertTrue(any(token in error for error in errors), errors)

    def test_driver_register_bank_example_matches_public_execution(self) -> None:
        path = Path("docs/examples/driver-register-bank-scenario.json")
        original = i18n.RepositoryView(use_index=False).read_text(path)
        changed = original.replace('"value": "0x12"', '"value": "0x13"')
        self.assertNotEqual(changed, original)
        errors: list[str] = []
        i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
        self.assertTrue(any("register-bank example differs" in error for error in errors), errors)

    def test_driver_interrupt_contract_and_evidence_remain_localized(self) -> None:
        for file, tokens in (
            ("driver-emulation.md", ("DriverInterrupts.h", "interrupt_events",
                                     "raw_vector", "translated_level", "claimed",
                                     "undelivered_reason", "source_request_index")),
            ("architecture-details.md", ("KernelResources", "KernelInterrupts",
                                  "KernelModelInterruptEvents", "KernelModelInterrupts")),
            ("testing-details.md", ("DriverInterruptScenarioTests.cpp", "KernelInterruptsTests.cpp",
                             "KernelInterruptBridgeTests.cpp", "SchedulerInterruptTests.cpp",
                             "DriverWDMInterruptTests.cpp", "NEVERD_WDM_INTERRUPT_CFG_FIXTURE")),
        ):
            path = Path("docs/zh-CN") / file
            original = i18n.RepositoryView(use_index=False).read_text(path)
            for token in tokens:
                with self.subTest(file=file, token=token):
                    errors: list[str] = []
                    changed = original.replace(token, "RemovedInterruptContract")
                    i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
                    self.assertTrue(any(token in error for error in errors), errors)

    def test_driver_interrupt_example_matches_public_execution(self) -> None:
        path = Path("docs/examples/driver-interrupt-scenario.json")
        original = i18n.RepositoryView(use_index=False).read_text(path)
        changed = original.replace('"after_100ns": 7', '"after_100ns": 8')
        self.assertNotEqual(changed, original)
        errors: list[str] = []
        i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
        self.assertTrue(any("interrupt example differs" in error for error in errors), errors)

    def test_driver_interrupt_example_rejects_malformed_json(self) -> None:
        path = Path("docs/examples/driver-interrupt-scenario.json")
        errors: list[str] = []
        i18n.validate_driver_documents(errors, _OverlayView({path: "{"}))
        self.assertTrue(any("interrupt example differs" in error for error in errors), errors)

    def test_driver_dma_contract_and_evidence_remain_localized(self) -> None:
        for file, tokens in (
            ("driver-emulation.md", ("DriverDMA.h", "dma_events", "dma_transfers",
                                     "logical_address", "map_registers", "read_memory",
                                     "write_memory", "DmaWritable", "IoGetDmaAdapter",
                                     "GetScatterGatherList", "PutScatterGatherList")),
            ("architecture-details.md", ("KernelPhysicalMemory", "KernelDMAEvents",
                                  "KernelModelPhysicalMemory", "KernelModelDMATransfers")),
            ("testing-details.md", ("DriverDMAScenarioTests.cpp", "KernelPhysicalMemoryTests.cpp",
                             "BackendBackingTests.cpp", "KernelDMATests.cpp",
                             "KernelDMABridgeTests.cpp", "SchedulerDMATests.cpp",
                             "DriverWDMDMATests.cpp", "NEVERD_WDM_DMA_CFG_FIXTURE")),
        ):
            path = Path("docs/zh-CN") / file
            original = i18n.RepositoryView(use_index=False).read_text(path)
            for token in tokens:
                with self.subTest(file=file, token=token):
                    errors: list[str] = []
                    changed = original.replace(token, "RemovedDmaContract")
                    i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
                    self.assertTrue(any(token in error for error in errors), errors)

    def test_driver_dma_example_matches_public_execution(self) -> None:
        path = Path("docs/examples/driver-dma-scenario.json")
        original = i18n.RepositoryView(use_index=False).read_text(path)
        changed = original.replace('"after_100ns": 5', '"after_100ns": 6')
        self.assertNotEqual(changed, original)
        errors: list[str] = []
        i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
        self.assertTrue(any("DMA example differs" in error for error in errors), errors)

    def test_driver_dma_example_rejects_malformed_json(self) -> None:
        path = Path("docs/examples/driver-dma-scenario.json")
        errors: list[str] = []
        i18n.validate_driver_documents(errors, _OverlayView({path: "{"}))
        self.assertTrue(any("DMA example differs" in error for error in errors), errors)

    def test_driver_dma_channel_contract_and_evidence_remain_localized(self) -> None:
        for file, tokens in (
            ("driver-emulation.md", ("AllocateAdapterChannel", "MapTransfer",
                                     "FlushAdapterBuffers", "FreeMapRegisters",
                                     "KeFlushIoBuffers", "CurrentIrp",
                                     "driver-dma-channel-scenario.json")),
            ("architecture-details.md", ("KernelDMAChannels", "KernelModelDMAChannels",
                                  "DMAAdapterControl")),
            ("testing-details.md", ("KernelDMAChannelTests.cpp", "KernelDMAChannelBridgeTests.cpp",
                             "DriverWDMDMAChannelTests.cpp", "NEVERD_WDM_DMA_CHANNEL_CFG_FIXTURE",
                             "test_driver_dma_channel_integration.py")),
        ):
            path = Path("docs/zh-CN") / file
            original = i18n.RepositoryView(use_index=False).read_text(path)
            for token in tokens:
                with self.subTest(file=file, token=token):
                    errors: list[str] = []
                    changed = original.replace(token, "RemovedChannelContract")
                    i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
                    self.assertTrue(any(token in error for error in errors), errors)

    def test_driver_dma_channel_example_matches_public_execution(self) -> None:
        path = Path("docs/examples/driver-dma-channel-scenario.json")
        original = i18n.RepositoryView(use_index=False).read_text(path)
        changed = original.replace('"length": 32', '"length": 31')
        self.assertNotEqual(changed, original)
        errors: list[str] = []
        i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
        self.assertTrue(any("DMA channel example differs" in error for error in errors), errors)

    def test_driver_dma_channel_example_rejects_malformed_json(self) -> None:
        path = Path("docs/examples/driver-dma-channel-scenario.json")
        errors: list[str] = []
        i18n.validate_driver_documents(errors, _OverlayView({path: "{"}))
        self.assertTrue(any("DMA channel example differs" in error for error in errors), errors)

    def test_driver_seh_contract_and_evidence_remain_localized(self) -> None:
        for file, tokens in (
            ("driver-emulation.md", ("ExRaiseStatus", "ExRaiseAccessViolation",
                                     "ExRaiseDatatypeMisalignment", "APC_LEVEL",
                                     "EXCEPTION_EXECUTE_HANDLER", "GetExceptionCode",
                                     "ProbeForRead", "ProbeForWrite",
                                     "driver-seh-scenario.json")),
            ("architecture-details.md", ("KernelGuestException", "X64SEH")),
            ("testing-details.md", ("KernelSEHTests.cpp", "KernelExceptionTests.cpp",
                             "DriverWDMSEHTests.cpp", "NEVERD_WDM_SEH_CFG_FIXTURE",
                             "test_driver_seh_integration.py")),
        ):
            path = Path("docs/zh-CN") / file
            original = i18n.RepositoryView(use_index=False).read_text(path)
            for token in tokens:
                with self.subTest(file=file, token=token):
                    errors: list[str] = []
                    changed = original.replace(token, "RemovedSEHContract")
                    i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
                    self.assertTrue(any(token in error for error in errors), errors)

    def test_driver_seh_example_matches_public_execution(self) -> None:
        path = Path("docs/examples/driver-seh-scenario.json")
        original = i18n.RepositoryView(use_index=False).read_text(path)
        changed = original.replace('"unload": true', '"unload": false')
        self.assertNotEqual(changed, original)
        errors: list[str] = []
        i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
        self.assertTrue(any("SEH example differs" in error for error in errors), errors)

    def test_driver_seh_example_rejects_malformed_json(self) -> None:
        path = Path("docs/examples/driver-seh-scenario.json")
        errors: list[str] = []
        i18n.validate_driver_documents(errors, _OverlayView({path: "{"}))
        self.assertTrue(any("SEH example differs" in error for error in errors), errors)

    def test_driver_remove_lock_contract_and_evidence_remain_localized(self) -> None:
        for file, tokens in (
            ("driver-emulation.md", ("IoInitializeRemoveLockEx", "IoAcquireRemoveLockEx",
                                      "IoReleaseRemoveLockEx", "IoReleaseRemoveLockAndWaitEx",
                                      "STATUS_DELETE_PENDING", "Driver Verifier")),
            ("architecture-details.md", ("KernelRemoveLocks",)),
            ("testing-details.md", ("KernelRemoveLocksTests.cpp", "KernelRemoveLockBridgeTests.cpp",
                            "DriverWDMRemoveLockTests.cpp", "NEVERD_WDM_REMOVE_LOCK_FIXTURE",
                            "NEVERD_WDM_REMOVE_LOCK_CFG_FIXTURE",
                            "NEVERD_WDM_REMOVE_LOCK_DBG_FIXTURE",
                            "NEVERD_WDM_REMOVE_LOCK_DBG_CFG_FIXTURE")),
        ):
            path = Path("docs/zh-CN") / file
            original = i18n.RepositoryView(use_index=False).read_text(path)
            for token in tokens:
                with self.subTest(file=file, token=token):
                    errors: list[str] = []
                    changed = original.replace(token, "RemovedLockContract")
                    i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
                    self.assertTrue(any(token in error for error in errors), errors)

    def test_driver_power_contract_and_evidence_remain_localized(self) -> None:
        for file, tokens in (
            ("driver-emulation.md", ("initial_reported_device_power", "requested_device_power",
                                      "power_type", "power_state", "power_action",
                                      "system_context", "response_index", "origin",
                                      "requested_device_object", "device_state_before",
                                      "device_state_after", "system_state_before",
                                      "system_state_after", "reported_device_power",
                                      "DO_POWER_PAGABLE", "DO_POWER_INRUSH",
                                      "driver-power-scenario.json")),
            ("architecture-details.md", ("DriverPower.def", "DriverPowerOperation",
                                 "KernelModelPowerRequests", "KernelModelPowerCompletion")),
            ("testing-details.md", ("DriverPowerScenarioTests.cpp", "KernelPowerRequestTests.cpp",
                            "KernelPowerCompletionTests.cpp", "DriverWDMPowerTests.cpp",
                            "NEVERD_WDM_POWER_FIXTURE", "NEVERD_WDM_POWER_CFG_FIXTURE")),
        ):
            path = Path("docs/zh-CN") / file
            original = i18n.RepositoryView(use_index=False).read_text(path)
            for token in tokens:
                with self.subTest(file=file, token=token):
                    errors: list[str] = []
                    changed = original.replace(token, "RemovedPowerContract")
                    i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
                    self.assertTrue(any(token in error for error in errors), errors)

    def test_driver_pnp_contract_and_evidence_remain_localized(self) -> None:
        for file, tokens in (
            ("driver-emulation.md", ("configuration.pnp_devices", "resource_free",
                                      "initial_device_power", "initial_system_power",
                                      "device_id", "bus_completion", "delay_100ns",
                                      "query_remove", "cancel_remove", "add_device_status",
                                      "query_stop", "cancel_stop", "surprise_removal",
                                      "STATUS_RESOURCE_REQUIREMENTS_CHANGED", "0x119",
                                      "provider_present", "bus_received_at_100ns",
                                      "bus_completed_at_100ns", "add_device:<ID>")),
            ("architecture-details.md", ("DriverPnp.h", "DeviceLifecycle.def",
                                 "devicePnpFinalStatusError",
                                 "KernelModelPnpDevices", "KernelModelPnpRequests",
                                 "KernelModelPnpCompletion")),
            ("testing-details.md", ("DriverPnpScenarioTests.cpp", "KernelPnpDeviceTests.cpp",
                            "KernelPnpRequestTests.cpp", "KernelPnpCompletionTests.cpp",
                            "DriverWDMPnpTests.cpp", "NEVERD_WDM_PNP_FIXTURE",
                            "NEVERD_WDM_PNP_CFG_FIXTURE")),
        ):
            path = Path("docs/zh-CN") / file
            original = i18n.RepositoryView(use_index=False).read_text(path)
            for token in tokens:
                with self.subTest(file=file, token=token):
                    errors: list[str] = []
                    changed = original.replace(token, "RemovedContract")
                    i18n.validate_driver_documents(errors, _OverlayView({path: changed}))
                    self.assertTrue(any(token in error for error in errors), errors)

    def test_repository_documentation_matrix_is_valid(self) -> None:
        """Exercise the same working-tree validation that the CLI performs."""
        errors: list[str] = []
        view = i18n.RepositoryView(use_index=False)
        i18n.validate_matrix(errors, view)
        existing = tuple(path for path in i18n.MARKDOWN_DOCS if view.exists(path))
        i18n.validate_links(existing, errors, view)
        i18n.validate_markdown_structure(existing, errors, view)
        self.assertEqual(errors, [])

    def test_android_index_and_command_contract_cannot_silently_drift(self) -> None:
        view = i18n.RepositoryView(use_index=False)
        for path, token in (
            (Path("README.md"), "docs/android.md"),
            (Path("docs/zh-CN/README.md"), "android.md"),
            (Path("docs/android.md"), "--max-bytes"),
            (Path("docs/zh-CN/android.md"), "java_source_count"),
            (Path("docs/zh-CN/android.md"), "dex-code-references"),
            (Path("docs/ja/android.md"), "target_utf16"),
            (Path("docs/fr/testing-details.md"), "NEVERD_REFERENCE_TEST_BINARY"),
        ):
            with self.subTest(path=path, token=token):
                self.assertIn(token, view.read_text(path))
                broken = view.read_text(path).replace(token, "removed-contract-token")
                errors: list[str] = []
                i18n.validate_matrix(errors, _OverlayView({path: broken}))
                self.assertTrue(any(token in error for error in errors), errors)

    @staticmethod
    def _android_readme_examples() -> dict[Path, str]:
        links = (
            (Path("README.md"), "docs/android.md"),
            *(
                (Path(f"docs/{locale}/project.md"), "android.md")
                for locale in i18n.LOCALES
            ),
        )
        return {
            path: (
                f"Use `neverd mobile`; see [Android]({target}).\n\n"
                "| Command | Guide |\n"
                "|---------|-------|\n"
                f"| `mobile` | [Android]({target}) |\n"
            )
            for path, target in links
        }

    def test_android_readme_rows_require_their_own_guide_link(self) -> None:
        complete = self._android_readme_examples()
        errors: list[str] = []
        i18n.validate_mobile_readme_entries(errors, _PathTextView(complete))
        self.assertEqual(errors, [])
        for path, text in complete.items():
            row = next(
                line for line in text.splitlines() if line.startswith("| `mobile` |")
            )
            wrong_target = (
                "docs/zh-CN/android.md" if path == Path("README.md") else "../android.md"
            )
            for mutation, replacement, diagnostic in (
                ("missing", "", "expected one mobile CLI table row, found 0"),
                (
                    "fenced", f"```text\n{row}\n```",
                    "expected one mobile CLI table row, found 0",
                ),
                (
                    "duplicate", f"{row}\n{row}",
                    "expected one mobile CLI table row, found 2",
                ),
                (
                    "wrong guide", f"| `mobile` | [Android]({wrong_target}) |",
                    "mobile CLI table row must link to",
                ),
            ):
                with self.subTest(path=path, mutation=mutation):
                    texts = {**complete, path: text.replace(row, replacement)}
                    errors = []
                    i18n.validate_mobile_readme_entries(errors, _PathTextView(texts))
                    self.assertEqual(len(errors), 1, errors)
                    self.assertIn(f"{path.as_posix()}: {diagnostic}", errors[0])

    def test_android_translated_commands_and_json_match_english(self) -> None:
        english_path = Path("docs/android.md")
        english = i18n.RepositoryView(use_index=False).read_text(english_path)
        localized_paths = tuple(
            Path(f"docs/{locale}/android.md") for locale in i18n.LOCALES
        )
        complete = {path: english for path in (english_path, *localized_paths)}
        first_path = localized_paths[0]
        directory_body = next(
            body for info, body in i18n.markdown_fenced_blocks(english) if info == "text"
        )
        complete[first_path] = english.replace(directory_body, "translated directory descriptions")
        errors: list[str] = []
        i18n.validate_mobile_examples(errors, _PathTextView(complete))
        self.assertEqual(errors, [])

        for path in localized_paths:
            for original, replacement in (
                ("--max-bytes=4294967296", "--max-byte=4294967296"),
                (r".\build\bin\neverd.exe", r".\build\bin\neverd-wrong.exe"),
                ('"java_source_count": 2', '"java_source_count": 3'),
                ("```powershell", "```text"),
            ):
                with self.subTest(path=path, mutation=original):
                    self.assertIn(original, english)
                    texts = {**complete, path: english.replace(original, replacement, 1)}
                    errors = []
                    i18n.validate_mobile_examples(errors, _PathTextView(texts))
                    self.assertEqual(len(errors), 1, errors)
                    self.assertIn(path.as_posix(), errors[0])
                    self.assertIn("must match docs/android.md", errors[0])

    def test_mobile_overview_is_required_in_every_locale(self) -> None:
        for locale in i18n.LOCALES:
            path = Path(f"docs/{locale}/mobile.md")
            with self.subTest(locale=locale):
                view = i18n.RepositoryView(use_index=False)
                exists = view.exists
                errors: list[str] = []
                with patch.object(view, "exists", side_effect=lambda p: p != path and exists(p)):
                    i18n.validate_matrix(errors, view)
                self.assertIn(
                    f"missing localized documentation file: {path.as_posix()}", errors
                )

    def test_mobile_overview_translated_commands_match_english(self) -> None:
        view = i18n.RepositoryView(use_index=False)
        for locale in i18n.LOCALES:
            path = Path(f"docs/{locale}/mobile.md")
            original = view.read_text(path)
            for command in (
                "neverd mobile classes.dex -o recovered-dex",
                "neverd mobile executable -o metadata --metadata-only",
                "cmake --build build --target check-neverd-mobile-ios",
            ):
                with self.subTest(locale=locale, command=command):
                    self.assertIn(command, original)
                    errors: list[str] = []
                    i18n.validate_mobile_examples(errors, _OverlayView({
                        path: original.replace(command, "removed-command", 1),
                    }), "mobile")
                    self.assertEqual(len(errors), 1, errors)
                    self.assertIn(path.as_posix(), errors[0])
                    self.assertIn("must match docs/mobile.md exactly", errors[0])

    def test_mobile_overview_entries_cannot_fall_back_to_english(self) -> None:
        view = i18n.RepositoryView(use_index=False)
        for locale in i18n.LOCALES:
            for name in ("README.md", "android.md", "ios.md"):
                path = Path(f"docs/{locale}/{name}")
                with self.subTest(path=path):
                    original = view.read_text(path)
                    self.assertIn("(mobile.md)", original)
                    errors: list[str] = []
                    i18n.validate_mobile_overview_links(errors, _OverlayView({
                        path: original.replace("(mobile.md)", "(../mobile.md)"),
                    }))
                    self.assertEqual(errors, [
                        f"{path.as_posix()}: must link to its local mobile.md overview",
                    ])

    def test_mobile_overview_inline_queries_cannot_drift_or_disappear(self) -> None:
        view = i18n.RepositoryView(use_index=False)
        for locale in i18n.LOCALES:
            path = Path(f"docs/{locale}/mobile.md")
            original = view.read_text(path)
            for command in (
                "neverd mobile app.apk --list-classes",
                "neverd mobile app.apk --find-refs string --query 'example' --json",
            ):
                for replacement in ("removed-query-command", command + " --incorrect"):
                    with self.subTest(locale=locale, command=command, replacement=replacement):
                        self.assertIn(f"`{command}`", original)
                        errors: list[str] = []
                        i18n.validate_mobile_examples(errors, _OverlayView({
                            path: original.replace(f"`{command}`", f"`{replacement}`", 1),
                        }), "mobile")
                        self.assertEqual(errors, [
                            f"{path.as_posix()}: mobile inline CLI commands "
                            "must match docs/mobile.md exactly",
                        ])

    def test_mobile_overview_language_selector_requires_all_locales(self) -> None:
        view = i18n.RepositoryView(use_index=False)
        for path in i18n.MOBILE_OVERVIEW_DOCS:
            original = view.read_text(path)
            for target_path in i18n.MOBILE_OVERVIEW_DOCS:
                target = i18n.posixpath.relpath(
                    target_path.as_posix(), path.parent.as_posix()
                )
                with self.subTest(path=path, target=target):
                    self.assertIn(f"({target})", original)
                    errors: list[str] = []
                    i18n.validate_mobile_overview_links(errors, _OverlayView({
                        path: original.replace(f"({target})", "(missing-overview.md)"),
                    }))
                    self.assertEqual(errors, [
                        f"{path.as_posix()}: mobile language selector must link to {target!r}",
                    ])

    def test_mobile_runtime_rejects_obsolete_interpreter_and_helper_contracts(self) -> None:
        view = i18n.RepositoryView(use_index=False)
        examples = (
            (Path("docs/android.md"), "\nneverd mobile app.apk --python python3\n"),
            (Path("docs/ru/ios.md"), "\n`NEVERD_PYTHON`\n"),
            (Path("docs/mobile.md"), "\nDistribute the sibling `mobile/` directory.\n"),
            (Path("docs/zh-CN/mobile.md"), "\n```sh\nneverd mobile a.apk --python python3\n```\n"),
            *(
                (Path(f"docs/{locale}/mobile.md"), "\n`NEVERD_PYTHON`\n")
                for locale in i18n.LOCALES
            ),
            (Path("docs/es/project.md"), "\n`neverd mobile` requires Python 3.10+.\n"),
            (Path("docs/ja/android.md"), "\n| Python | Python 3.10+ | PATH |\n"),
            (Path("docs/es/README.md"), "\n| [Android](android.md) | Python 3.10+ |\n"),
            (Path("docs/ar/README.md"), "\n`NEVERD_PYTHON`\n"),
            (Path("docs/ios.md"), "\nneverd mobile App.app --swift-demangle tool\n"),
            (Path("docs/zh-CN/ios.md"), "\n`NEVERD_SWIFT_DEMANGLE`\n"),
            (Path("docs/ja/ios.md"), "\n`xcrun --find swift-demangle`\n"),
            (Path("docs/android.md"), "\nneverd mobile app.apk --jadx tool\n"),
            (Path("docs/zh-CN/mobile.md"), "\n`NEVERD_JADX`\n"),
            (Path("README.md"), "\nRun scripts/test_mobile_android_backend.py.\n"),
        )
        for path, addition in examples:
            with self.subTest(path=path):
                errors: list[str] = []
                i18n.validate_mobile_native_runtime(errors, _OverlayView({
                    path: view.read_text(path) + addition,
                }))
                self.assertEqual(len(errors), 1, errors)
                self.assertIn(path.as_posix(), errors[0])

    def test_ios_builtin_signature_component_is_required_in_prose(self) -> None:
        view = i18n.RepositoryView(use_index=False)
        paths = (
            Path("docs/ios.md"), *i18n.MOBILE_OVERVIEW_DOCS,
            *(Path(f"docs/{locale}/ios.md") for locale in i18n.LOCALES),
        )
        for path in paths:
            with self.subTest(path=path):
                original = view.read_text(path)
                self.assertIn("LLVMSwiftDemangle", original)
                text = original.replace("LLVMSwiftDemangle", "removed-component")
                text += "\n```text\nLLVMSwiftDemangle\n```\n"
                errors: list[str] = []
                i18n.validate_mobile_native_runtime(errors, _OverlayView({path: text}))
                self.assertEqual(len(errors), 1, errors)
                self.assertIn(path.as_posix(), errors[0])
                self.assertIn("LLVM component prose", errors[0])

    def test_mobile_native_runtime_marker_must_be_in_localized_prose(self) -> None:
        view = i18n.RepositoryView(use_index=False)
        for stem in ("android", "ios", "mobile"):
            for locale in i18n.LOCALES:
                path = Path(f"docs/{locale}/{stem}.md")
                text = view.read_text(path)
                self.assertIn("C++20", text)
                errors: list[str] = []
                i18n.validate_mobile_native_runtime(errors, _OverlayView({
                    path: text.replace("C++20", "C++") + "\n```text\nC++20\n```\n",
                }))
                self.assertEqual(len(errors), 1, errors)
                self.assertIn("requires C++20 prose", errors[0])

    def test_mobile_native_runtime_guard_preserves_python_plugin_and_test_docs(self) -> None:
        path = Path("README.md")
        text = i18n.RepositoryView(use_index=False).read_text(path)
        errors: list[str] = []
        i18n.validate_mobile_native_runtime(errors, _OverlayView({
            path: text + "\nThe optional Python 3.10 plugin SDK remains available.\n"
            "\n```sh\npython3 scripts/test_mobile_android_internal.py --d8 PATH --neverd build/bin/neverd\n```\n",
        }))
        self.assertEqual(errors, [])

    def test_ios_identity_schema_and_localized_links_are_required(self) -> None:
        view = i18n.RepositoryView(use_index=False)
        for path, token in (
            (Path("README.md"), "docs/ios.md"),
            (Path("docs/zh-CN/README.md"), "ios.md"),
            (Path("docs/ios.md"), "method_identities"),
            (Path("docs/zh-TW/ios.md"), "{entry, mangled_symbol}"),
        ):
            with self.subTest(path=path, token=token):
                original = view.read_text(path)
                self.assertIn(token, original)
                errors: list[str] = []
                i18n.validate_matrix(errors, _OverlayView({
                    path: original.replace(token, "removed-ios-contract")
                }))
                self.assertTrue(any(token in error for error in errors), errors)

    def test_ios_synchronized_cleanup_contract_is_required_in_every_guide(self) -> None:
        view = i18n.RepositoryView(use_index=False)
        paths = (Path("docs/ios.md"), *(Path(f"docs/{locale}/ios.md") for locale in i18n.LOCALES))
        for path in paths:
            with self.subTest(path=path):
                original = view.read_text(path)
                paragraph = next(
                    part for part in original.split("\n\n")
                    if "required_cflags" in part
                )
                errors: list[str] = []
                i18n.require_tokens(
                    path, i18n.GUIDE_REQUIRED_TOKENS["ios"], errors,
                    _OverlayView({path: original.replace(paragraph, "")}),
                )
                for token in ("@synchronized", "required_cflags", "-fexceptions"):
                    self.assertTrue(any(token in error for error in errors), errors)

    def test_ios_translated_examples_and_mobile_rows_do_not_drift(self) -> None:
        view = i18n.RepositoryView(use_index=False)
        for locale in i18n.LOCALES:
            path = Path(f"docs/{locale}/ios.md")
            original = view.read_text(path)
            errors: list[str] = []
            i18n.validate_mobile_examples(errors, _OverlayView({
                path: original.replace("--format=swift-methods", "--format=swift-incorrect", 1)
            }), "ios")
            self.assertEqual(len(errors), 1, errors)
            self.assertIn(path.as_posix(), errors[0])
            project = Path(f"docs/{locale}/project.md")
            original = view.read_text(project)
            row = next(line for line in original.splitlines() if line.startswith("| `mobile` |"))
            errors = []
            i18n.validate_mobile_readme_entries(errors, _OverlayView({
                project: original.replace(row, row.replace("ios.md", "../ios.md"))
            }), "ios")
            self.assertEqual(len(errors), 1, errors)
            self.assertIn("ios.md", errors[0])

    def test_every_english_document_has_a_counterpart_in_every_locale(self) -> None:
        self.assertEqual(
            set(i18n.LOCALES),
            {"ar", "de", "es", "fr", "it", "ja", "ko", "ru", "zh-CN", "zh-TW"},
        )
        for locale in i18n.LOCALES:
            localized = i18n.localized_paths(locale)
            with self.subTest(locale=locale):
                self.assertEqual(len(localized), len(i18n.ENGLISH_DOCS))
                for path in localized:
                    self.assertTrue(path.is_relative_to(Path("docs") / locale), path)
                    self.assertFalse(path.name.endswith(f".{locale}.md"), path)
                    self.assertIn(path, i18n.MARKDOWN_DOCS)

    def test_every_architecture_locale_rejects_each_missing_semantic_token(
        self,
    ) -> None:
        capability_tokens = {
            "translation.runtime-contract": (
                "`TranslationObjectCompilerV1`",
                "`TranslationObjectRequestV1`",
                "`ProvenSemanticAndLLVM`",
                "`neverd_translate_x86_64_block_to_aarch64_object_v1`",
                "`translate_x86_64_block_to_aarch64_object`",
                "`neverd translate-object`",
            ),
            "translation.executable-engine": (
                "`verifyTranslationLinkGraphV1`",
                "`linkTranslationObjectV1`",
                "`NativeTranslationSessionV1`",
            ),
            "exception.rewrite.end-to-end": (
                "`__unwind_info`",
                "`__TEXT,__unwind_info`",
                "`__LINKEDIT`",
            ),
            "exception.itanium.ada-d": (
                "`Exception_Id`",
                "`ClassInfo`",
                "`std::type_info`",
                "`invoke`",
                "`landingpad`",
            ),
        }
        architecture_paths = (
            Path("docs/architecture-details.md"),
            *(Path(f"docs/{locale}/architecture-details.md") for locale in i18n.LOCALES),
        )
        self.assertEqual(i18n.ARCHITECTURE_CAPABILITY_TOKENS, capability_tokens)
        self.assertEqual(i18n.ARCHITECTURE_DOCS, architecture_paths)

        all_tokens = tuple(
            token for tokens in capability_tokens.values() for token in tokens
        )
        complete_text = "\n".join(all_tokens)
        for path in architecture_paths:
            for capability_id, tokens in capability_tokens.items():
                for missing_token in tokens:
                    with self.subTest(
                        path=path,
                        capability_id=capability_id,
                        missing_token=missing_token,
                    ):
                        texts = dict.fromkeys(architecture_paths, complete_text)
                        texts[path] = "\n".join(
                            token for token in all_tokens if token != missing_token
                        )
                        errors: list[str] = []
                        i18n.validate_architecture_semantics(
                            errors, _PathTextView(texts)
                        )
                        self.assertEqual(
                            errors,
                            [
                                f"{path.as_posix()}: architecture capability "
                                f"{capability_id!r} missing required token "
                                f"{missing_token!r}"
                            ],
                        )

    def test_matrix_runs_the_architecture_semantic_guard(self) -> None:
        path = Path("docs/zh-CN/architecture-details.md")
        token = "`neverd translate-object`"
        text = i18n.RepositoryView(use_index=False).read_text(path)
        self.assertIn(token, text)
        errors: list[str] = []

        i18n.validate_matrix(errors, _OverlayView({path: text.replace(token, "")}))

        self.assertIn(
            f"{path.as_posix()}: architecture capability "
            f"'translation.runtime-contract' "
            f"missing required token {token!r}",
            errors,
        )

    def test_sbf_evidence_guard_rejects_each_stale_provenance_token(self) -> None:
        guide_tokens, testing_tokens = self._sbf_evidence_tokens()
        complete_guide = "\n".join(guide_tokens)
        complete_testing = "\n".join(testing_tokens)
        paths = (*i18n.SBF_GUIDE_DOCS, *i18n.SBF_TESTING_DOCS)

        for path in paths:
            base = complete_guide if path in i18n.SBF_GUIDE_DOCS else complete_testing
            for stale_token in i18n.SBF_STALE_EVIDENCE_TOKENS:
                with self.subTest(path=path, stale_token=stale_token):
                    texts = {
                        candidate: (
                            complete_guide
                            if candidate in i18n.SBF_GUIDE_DOCS
                            else complete_testing
                        )
                        for candidate in paths
                    }
                    texts[path] = f"{base}\n{stale_token}\n"
                    errors: list[str] = []
                    i18n.validate_sbf_evidence(errors, _PathTextView(texts))
                    self.assertEqual(
                        errors,
                        [
                            f"{path.as_posix()}: stale SBF evidence token "
                            f"{stale_token!r}"
                        ],
                    )

    def test_sbf_guide_tokens_cover_observable_runtime_feature_contract(self) -> None:
        guide_tokens, _testing_tokens = self._sbf_evidence_tokens()
        required = {
            "RuntimeFeatureMask",
            "RuntimeFeatureDisposition",
            "FeatureSnapshot",
            "SBFAnalysisLimits.def",
            "SBFOfficialExecutionConstants.def",
            "CPI/PDA",
            "MaxModeledScratchBytes",
            "1,024",
            "ScratchFlowRetainedByteBudget",
            "16,777,216",
            "ScratchRecoveryPrecision::BlockLocal",
            "recovery scratch-precision=block-local",
            "disable_deploy_of_alloc_free_syscall",
            "simplify_alt_bn128_syscall_error_codes",
            "abort_on_invalid_curve",
            "deplete_cu_meter_on_vm_failure",
            "fix_alt_bn128_multiplication_input_length",
            "raise_cpi_nesting_limit_to_8",
            "increase_cpi_account_info_limit",
            "poseidon_enforce_padding",
            "fix_alt_bn128_pairing_length_check",
            "alt_bn128_little_endian",
            "enable_alt_bn128_g2_syscalls",
            "ezBPF",
            "88829078a6d7682a2baed0d696d500401c263750",
            "SBFOfficialExecutionConstants.def",
            "r2ghidra-solana",
            "radare2-solana",
            "SBPF-3-1",
            "eca0b8e2d307e00991e289b8f9b0f45743819f1b",
            "292d845681be377cadc9959a74c2cadeb6e7f412",
            "0e602c93007faa96bccb8e1e12040954ff108b6f",
            "C-like-pdg",
            "38",
            "89",
            "441305159",
            "433055669",
            "487238699",
            "VirtualAddressSpaceAdjustments",
        }

        self.assertLessEqual(required, set(guide_tokens))
        self.assertLessEqual(
            set(i18n.SBF_SCRATCH_PROSE_MARKERS),
            set(i18n.SBF_GUIDE_EVIDENCE_TOKENS),
        )
        for natural_language_fragment in (
            "scratch consumer",
            "whole-CFG fixed point",
            "analysis policy",
            "protocol limits",
            "program point",
            "logical retained estimate",
            "block-local replay",
            "sound",
            "same-block stores",
            "half-converged must-facts",
            "strict ELF differential",
            "CPI target built-in",
            "external runtime",
            "RPC activation audit",
        ):
            self.assertNotIn(natural_language_fragment, i18n.SBF_GUIDE_EVIDENCE_TOKENS)

    def test_sbf_execution_matrix_tokens_preserve_separate_case_totals(self) -> None:
        required = {
            "(Version,Opcode)",
            "508",
            "58",
            "566",
            "1,411",
            "41",
        }
        self.assertEqual(set(i18n.SBF_EXECUTION_MATRIX_MARKERS), required)
        self.assertIn("508", required)
        self.assertIn("58", required)
        self.assertIn("566", required)
        self.assertIn("1,411", required)
        self.assertIn("41", required)
        self.assertNotIn("41-case", i18n.SBF_EXECUTION_MATRIX_MARKERS)

    def test_sbf_evidence_guard_rejects_missing_stable_tokens(self) -> None:
        guide_tokens, testing_tokens = self._sbf_evidence_tokens()
        complete_guide = "\n".join(guide_tokens)
        complete_testing = "\n".join(testing_tokens)
        paths = (*i18n.SBF_GUIDE_DOCS, *i18n.SBF_TESTING_DOCS)

        families = (
            (i18n.SBF_GUIDE_DOCS, guide_tokens, complete_guide),
            (
                i18n.SBF_TESTING_DOCS,
                testing_tokens,
                complete_testing,
            ),
        )
        for family_paths, required_tokens, complete_text in families:
            for path in family_paths:
                for missing_token in required_tokens:
                    with self.subTest(path=path, missing_token=missing_token):
                        texts = {
                            candidate: (
                                complete_guide
                                if candidate in i18n.SBF_GUIDE_DOCS
                                else complete_testing
                            )
                            for candidate in paths
                        }
                        texts[path] = "\n".join(
                            line
                            for line in complete_text.splitlines()
                            if line != missing_token
                        )
                        errors: list[str] = []
                        i18n.validate_sbf_evidence(errors, _PathTextView(texts))
                        self.assertEqual(
                            errors,
                            [
                                f"{path.as_posix()}: missing required token "
                                f"{missing_token!r}"
                            ],
                        )

    def test_sbf_production_authority_supplies_pins_and_protocol_limits(
        self,
    ) -> None:
        guide_tokens, testing_tokens = self._sbf_evidence_tokens()
        expected = {
            "2510663bb8d894e8e3094be351e4bb4b604f1f84",
            "ef210d67f2fabeee1730498188fa78854260c679",
            "122f32e571ce39face4beffaccea733e37c207fd",
            "68bb4af40235562e8852fa23d5727e49c2a0b862",
            "10'485'760",
            "65,536",
            "1,310,720",
        }
        self.assertLessEqual(expected, set(guide_tokens))
        self.assertLessEqual(expected - {"1,310,720"}, set(testing_tokens))
        self.assertNotIn("1,310,720", testing_tokens)

        checker_source = Path(i18n.__file__).read_text(encoding="utf-8")
        for token in expected:
            self.assertNotIn(f'"{token}"', checker_source)

    def test_sbf_authority_parser_follows_typed_def_values(self) -> None:
        upstream_revision = "a" * 40
        view = _PathTextView(
            {
                i18n.SBF_UPSTREAM_SOURCES_PATH: (
                    'SBF_UPSTREAM_SOURCE(Example, "example",\n'
                    f'                    "{upstream_revision}")\n'
                ),
                i18n.SBF_PROTOCOL_LIMITS_PATH: (
                    "SBF_PROTOCOL_LIMIT(InstructionByteCount, 8, Example)\n"
                    "SBF_PROTOCOL_LIMIT(LegacyProgramInstructionCount, "
                    "1'234, Example)\n"
                    "SBF_PROTOCOL_LIMIT(MaxProgramAccountDataSize, "
                    "5'678'912, Example)\n"
                ),
            }
        )
        errors: list[str] = []
        tokens = i18n.sbf_authority_evidence_tokens(errors, view)
        guide_tokens = i18n.sbf_guide_authority_evidence_tokens(errors, view)
        self.assertEqual(errors, [])
        self.assertEqual(
            tokens,
            (upstream_revision, "5'678'912", "1,234"),
        )
        self.assertEqual(
            guide_tokens,
            (upstream_revision, "5'678'912", "1,234", "709,864"),
        )

    def test_sbf_upstream_authority_rejects_a_truncated_revision(self) -> None:
        view = _PathTextView(
            {
                i18n.SBF_UPSTREAM_SOURCES_PATH: (
                    'SBF_UPSTREAM_SOURCE(Example, "example", "' + "a" * 39 + '")\n'
                )
            }
        )
        errors: list[str] = []

        revisions = i18n.sbf_upstream_source_revisions(errors, view)

        self.assertEqual(revisions, {})
        self.assertTrue(
            any("malformed SBF_UPSTREAM_SOURCE row" in error for error in errors),
            errors,
        )

    def test_sbf_protocol_authority_rejects_an_unknown_source(self) -> None:
        revision = "a" * 40
        view = _PathTextView(
            {
                i18n.SBF_UPSTREAM_SOURCES_PATH: (
                    f'SBF_UPSTREAM_SOURCE(Example, "example", "{revision}")\n'
                ),
                i18n.SBF_PROTOCOL_LIMITS_PATH: (
                    "SBF_PROTOCOL_LIMIT(InstructionByteCount, 8, Typo)\n"
                ),
            }
        )
        errors: list[str] = []
        revisions = i18n.sbf_upstream_source_revisions(errors, view)

        limits = i18n.sbf_protocol_limits(errors, view, revisions)

        self.assertEqual(limits, {"InstructionByteCount": ("8", "Typo")})
        self.assertTrue(
            any("references unknown source 'Typo'" in error for error in errors),
            errors,
        )

    def test_sbf_analysis_budget_parser_follows_typed_def_values(self) -> None:
        view = _PathTextView(
            {
                i18n.SBF_ANALYSIS_LIMITS_PATH: (
                    "SBF_ANALYSIS_LIMIT(MaxModeledScratchBytes, 2'048)\n"
                    "SBF_ANALYSIS_LIMIT(ScratchFlowRetainedByteBudget, "
                    "16'777'216)\n"
                )
            }
        )
        errors: list[str] = []

        tokens = i18n.sbf_analysis_evidence_tokens(errors, view)

        self.assertEqual(errors, [])
        self.assertEqual(tokens, ("2,048", "16,777,216"))
        checker_source = Path(i18n.__file__).read_text(encoding="utf-8")
        self.assertNotIn('"1,024"', checker_source)
        self.assertNotIn('"8,388,608"', checker_source)

    def test_sbf_c_status_parser_follows_typed_def_values(self) -> None:
        view = _PathTextView(
            {
                i18n.SBF_SOURCE_STATUSES_PATH: (
                    "SBF_SOURCE_SUCCESS(Ok, None, STATUS_OK, 3)\n"
                    "SBF_SOURCE_C_V1_ERROR(Bad)\n"
                    "SBF_SOURCE_ERROR(Bad, Bad, STATUS_BAD, 7, 0)\n"
                    "SBF_SOURCE_ERROR(New, New, STATUS_NEW, 11, 1)\n"
                )
            }
        )
        errors: list[str] = []

        v1_body, v2_body = i18n.sbf_c_status_bodies(errors, view)

        self.assertEqual(errors, [])
        self.assertEqual(v1_body, "STATUS_OK = 3,\nSTATUS_BAD = 7,")
        self.assertEqual(v2_body, "STATUS_NEW = 11,")
        checker_source = Path(i18n.__file__).read_text(encoding="utf-8")
        self.assertNotIn('"NEVERD_SBF_OK = 0,"', checker_source)
        self.assertNotIn('"NEVERD_SBF_INVALID_BRANCH = 10,"', checker_source)

    def test_sbf_comparison_authority_is_not_hardcoded_in_checker(self) -> None:
        errors: list[str] = []
        tools = i18n.sbf_comparison_tools(errors, i18n.RepositoryView(use_index=False))
        self.assertEqual(errors, [])

        checker_source = Path(i18n.__file__).read_text(encoding="utf-8")
        for _tool_id, display_name, revision in tools:
            with self.subTest(display_name=display_name):
                self.assertNotIn(f'"{display_name}"', checker_source)
                self.assertNotIn(f'"{revision}"', checker_source)

    def test_sbf_comparison_tool_parser_follows_typed_def_values(self) -> None:
        first_revision = "a" * 40
        second_revision = "b" * 40
        view = _PathTextView(
            {
                i18n.SBF_COMPARISON_TOOLS_PATH: (
                    "// Rows may span lines, as LLVM-style .def files do.\n"
                    'SBF_COMPARISON_TOOL(First, "First tool",\n'
                    f'                    "{first_revision}")\n'
                    'SBF_COMPARISON_TOOL(Second, "Second tool", '
                    f'"{second_revision}")\n'
                )
            }
        )
        errors: list[str] = []

        tools = i18n.sbf_comparison_tools(errors, view)

        self.assertEqual(errors, [])
        self.assertEqual(
            tools,
            (
                ("First", "First tool", first_revision),
                ("Second", "Second tool", second_revision),
            ),
        )

    def test_sbf_comparison_authority_mutation_invalidates_every_guide(
        self,
    ) -> None:
        base = i18n.RepositoryView(use_index=False)
        source = base.read_text(i18n.SBF_COMPARISON_TOOLS_PATH)
        parse_errors: list[str] = []
        tools = i18n.sbf_comparison_tools(parse_errors, base)
        self.assertEqual(parse_errors, [])
        self.assertTrue(tools)

        _tool_id, display_name, _revision = tools[0]
        mutated_name = f"{display_name}-authority-mutation"
        mutated_source = source.replace(f'"{display_name}"', f'"{mutated_name}"', 1)
        self.assertNotEqual(mutated_source, source)

        errors: list[str] = []
        i18n.validate_sbf_evidence(
            errors,
            _OverlayView({i18n.SBF_COMPARISON_TOOLS_PATH: mutated_source}),
        )

        self.assertEqual(
            errors,
            [
                f"{path.as_posix()}: missing required token {mutated_name!r}"
                for path in i18n.SBF_GUIDE_DOCS
            ],
        )

    def test_sbf_comparison_authority_rejects_unknown_active_rows(self) -> None:
        base = i18n.RepositoryView(use_index=False)
        source = base.read_text(i18n.SBF_COMPARISON_TOOLS_PATH)
        mutated_source = source.replace(
            "SBF_COMPARISON_TOOL(Blueshift,",
            "SBF_COMPARISON_TOO(Blueshift,",
            1,
        )
        self.assertNotEqual(mutated_source, source)

        errors: list[str] = []
        i18n.sbf_comparison_tools(
            errors,
            _OverlayView({i18n.SBF_COMPARISON_TOOLS_PATH: mutated_source}),
        )

        self.assertEqual(len(errors), 1)
        self.assertIn("unknown active content", errors[0])
        self.assertIn("SBF_COMPARISON_TOO", errors[0])

    def test_sbf_comparison_authority_keeps_tool_revision_pairs(self) -> None:
        base = i18n.RepositoryView(use_index=False)
        source = base.read_text(i18n.SBF_COMPARISON_TOOLS_PATH)
        parse_errors: list[str] = []
        tools = i18n.sbf_comparison_tools(parse_errors, base)
        self.assertEqual(parse_errors, [])
        self.assertGreaterEqual(len(tools), 2)
        first = tools[0]
        second = tools[1]
        placeholder = "f" * 40
        swapped_source = (
            source.replace(first[2], placeholder, 1)
            .replace(second[2], first[2], 1)
            .replace(placeholder, second[2], 1)
        )

        errors: list[str] = []
        i18n.validate_sbf_evidence(
            errors,
            _OverlayView({i18n.SBF_COMPARISON_TOOLS_PATH: swapped_source}),
        )

        pair_errors = [
            error for error in errors if "is not paired with revision" in error
        ]
        self.assertEqual(len(pair_errors), 2 * len(i18n.SBF_GUIDE_DOCS))
        for path in i18n.SBF_GUIDE_DOCS:
            self.assertTrue(
                any(
                    path.as_posix() in error and first[1] in error
                    for error in pair_errors
                )
            )
            self.assertTrue(
                any(
                    path.as_posix() in error and second[1] in error
                    for error in pair_errors
                )
            )

    def test_sbf_comparison_pair_rejects_a_correct_pin_hiding_a_wrong_one(
        self,
    ) -> None:
        errors: list[str] = []
        tools = i18n.sbf_comparison_tools(errors, i18n.RepositoryView(use_index=False))
        self.assertEqual(errors, [])
        first = tools[0]
        wrong_revision = "0" * 40
        self.assertNotEqual(wrong_revision, first[2])
        text = (
            f"- {first[1]} at {wrong_revision}\n"
            "  This is a deliberately wrong local claim.\n\n"
            f"- {first[1]} at {first[2]}\n"
        )

        self.assertFalse(
            i18n.comparison_tool_revision_is_paired(
                text,
                first[1],
                first[2],
                tuple(tool[1] for tool in tools),
            )
        )

    def test_sbf_testing_row_guard_rejects_missing_target_or_artifact_marker(
        self,
    ) -> None:
        complete_row = (
            "| `unittests/sbf` | "
            + " ".join(i18n.SBF_TESTING_TARGET_TOKENS)
            + " | "
            + " ".join(i18n.SBF_TESTING_ARTIFACT_MARKERS)
            + " |\n"
        )
        path = i18n.SBF_TESTING_DOCS[0]
        texts = {candidate: complete_row for candidate in i18n.SBF_TESTING_DOCS}

        missing_target = i18n.SBF_TESTING_TARGET_TOKENS[-1]
        texts[path] = complete_row.replace(missing_target, "")
        errors: list[str] = []
        i18n.validate_sbf_testing_rows(errors, _PathTextView(texts))
        self.assertEqual(
            errors,
            [f"{path.as_posix()}: SBF testing row missing target {missing_target!r}"],
        )

        for missing_marker in i18n.SBF_TESTING_ARTIFACT_MARKERS:
            with self.subTest(missing_marker=missing_marker):
                texts[path] = complete_row.replace(missing_marker, "")
                errors = []
                i18n.validate_sbf_testing_rows(errors, _PathTextView(texts))
                self.assertEqual(
                    errors,
                    [
                        f"{path.as_posix()}: SBF testing row missing artifact "
                        f"marker {missing_marker!r}"
                    ],
                )

    def test_sbf_host_api_guard_rejects_missing_generated_symbol(self) -> None:
        complete_text = "\n".join(i18n.SBF_HOST_API_TOKENS)
        path = i18n.SBF_GUIDE_DOCS[0]
        texts = {candidate: complete_text for candidate in i18n.SBF_GUIDE_DOCS}
        for missing_token in (
            "neverd_sbf_environment_v2",
            "let _ = (hash, args);",
        ):
            with self.subTest(missing_token=missing_token):
                texts[path] = complete_text.replace(missing_token, "")
                errors: list[str] = []
                i18n.validate_sbf_host_api(errors, _OverlayView(texts))
                self.assertEqual(
                    errors,
                    [f"{path.as_posix()}: missing required token {missing_token!r}"],
                )

    def test_sbf_c_status_guard_rejects_mixed_v1_v2_domains(self) -> None:
        path = i18n.SBF_GUIDE_DOCS[0]
        source = i18n.RepositoryView(use_index=False).read_text(path)
        cases = (
            (
                source.replace(
                    "  NEVERD_SBF_EXECUTION_OVERRUN = 8,\n} neverd_sbf_status;",
                    "  NEVERD_SBF_EXECUTION_OVERRUN = 8,\n"
                    "  NEVERD_SBF_INVALID_REGISTER = 9,\n"
                    "} neverd_sbf_status;",
                    1,
                ),
                "C v1 status enum must match SBFSourceStatuses.def",
            ),
            (
                source.replace(
                    "  NEVERD_SBF_INVALID_BRANCH = 10,\n};",
                    "  NEVERD_SBF_INVALID_BRANCH = 11,\n};",
                    1,
                ),
                "C v2 status extensions must match SBFSourceStatuses.def",
            ),
        )
        for broken_text, message in cases:
            with self.subTest(message=message):
                errors: list[str] = []
                v1_body, v2_body = i18n.sbf_c_status_bodies(
                    errors, i18n.RepositoryView(use_index=False)
                )
                self.assertEqual(errors, [])
                i18n.validate_sbf_c_status_contract(
                    errors, path, broken_text, v1_body, v2_body
                )
                self.assertEqual(errors, [f"{path.as_posix()}: {message}"])

    def test_sbf_c_host_contract_uses_language_neutral_semantic_markers(self) -> None:
        self.assertEqual(
            tuple(group[0] for group in i18n.SBF_C_PROSE_MARKER_GROUPS),
            (
                "v1-load-store-nonzero",
                "v1-syscall-nonzero",
                "internal-invalid-instruction",
                "v2-exact-status",
                "operation-specific-fallback",
                "feature-aware-null-base-syscall",
            ),
        )

    def test_sbf_rust_prose_mutation_is_wired_into_matrix(self) -> None:
        path = Path("docs/zh-CN/sbf.md")
        source = i18n.RepositoryView(use_index=False).read_text(path)
        marker = "`v1-result-abi`"
        self.assertEqual(source.count(marker), 1)
        broken = source.replace(marker, "", 1)
        errors: list[str] = []
        i18n.validate_matrix(errors, _OverlayView({path: broken}))
        self.assertEqual(
            [error for error in errors if error.startswith(f"{path.as_posix()}:")],
            [f"{path.as_posix()}: Rust host prose missing required marker {marker!r}"],
        )

    def test_sbf_conformance_command_mutation_is_wired_into_matrix(self) -> None:
        path = Path("docs/zh-CN/sbf.md")
        source = i18n.RepositoryView(use_index=False).read_text(path)
        line = i18n.SBF_CONFORMANCE_COMMAND_LINES[1]
        self.assertEqual(source.count(line), 1)
        broken = source.replace(line + "\n", "", 1)
        errors: list[str] = []
        i18n.validate_matrix(errors, _OverlayView({path: broken}))
        self.assertEqual(
            [error for error in errors if error.startswith(f"{path.as_posix()}:")],
            [f"{path.as_posix()}: missing exact SBF conformance command block"],
        )

    def test_sbf_ownership_section_mutation_is_wired_into_matrix(self) -> None:
        path = Path("docs/zh-CN/testing-details.md")
        source = i18n.RepositoryView(use_index=False).read_text(path)
        headings = list(
            i18n.re.finditer(r"^(#{1,6})\s+([^\n]+)\n", source, flags=i18n.re.MULTILINE)
        )
        ownership_paragraph = None
        for index, heading in enumerate(headings):
            if len(heading.group(1)) != 3:
                continue
            end = len(source)
            for following in headings[index + 1 :]:
                if len(following.group(1)) <= 3:
                    end = following.start()
                    break
            body = i18n.without_markdown_fences(source[heading.end() : end])
            ownership_paragraph = next(
                (
                    paragraph
                    for paragraph in body.split("\n\n")
                    if "NeverDSBFISAConformanceTests" in paragraph
                    and "NeverDSBFUpstreamConformanceTests" in paragraph
                ),
                None,
            )
            if ownership_paragraph is not None:
                break
        self.assertIsNotNone(ownership_paragraph)
        broken = source.replace(ownership_paragraph, "", 1)
        errors: list[str] = []
        i18n.validate_matrix(errors, _OverlayView({path: broken}))
        self.assertEqual(
            [error for error in errors if error.startswith(f"{path.as_posix()}:")],
            [f"{path.as_posix()}: missing SBF testing ownership section"],
        )

    def test_sbf_c_host_prose_mutation_cannot_be_satisfied_by_code(self) -> None:
        path = Path("docs/zh-CN/sbf.md")
        source = i18n.RepositoryView(use_index=False).read_text(path)
        heading = i18n.re.search(
            r"^## [^\n]*C[^\n]*host[^\n]*\n",
            source,
            flags=i18n.re.IGNORECASE | i18n.re.MULTILINE,
        )
        self.assertIsNotNone(heading)
        next_heading = i18n.re.search(
            r"^## ", source[heading.end() :], flags=i18n.re.MULTILINE
        )
        end = (
            heading.end() + next_heading.start()
            if next_heading is not None
            else len(source)
        )
        section = source[heading.end() : end]
        prose = i18n.without_markdown_fences(section)
        semantic_paragraph = next(
            paragraph
            for paragraph in prose.split("\n\n")
            if all(
                token.casefold() in paragraph.casefold()
                for token in i18n.SBF_C_PROSE_MARKER_GROUPS[0]
            )
        )
        self.assertIn("NEVERD_SBF_MEMORY_ACCESS", semantic_paragraph)
        # Remove the prose paragraph while leaving the generated code intact;
        # the validator must not accept fenced API tokens as its evidence.
        broken_section = section.replace(semantic_paragraph, "", 1)
        broken = source[: heading.end()] + broken_section + source[end:]
        errors: list[str] = []
        i18n.validate_matrix(errors, _OverlayView({path: broken}))
        c_errors = [
            error
            for error in errors
            if error.startswith(f"{path.as_posix()}: C host prose")
        ]
        self.assertTrue(c_errors)

    def test_sbf_c_idl_setter_must_stay_inside_the_c_fence(self) -> None:
        path = Path("docs/zh-CN/sbf.md")
        source = i18n.RepositoryView(use_index=False).read_text(path)
        setter = "neverd_sbf_set_idl(session, idl_json);"
        self.assertEqual(source.count(setter), 1)
        broken = source.replace(setter, "", 1)
        errors: list[str] = []
        i18n.validate_sbf_c_api_examples(errors, _OverlayView({path: broken}))
        self.assertEqual(
            errors,
            [f"{path.as_posix()}: C host example missing fenced IDL setter"],
        )

    def test_sbf_scratch_policy_mutation_rejects_missing_stable_marker(self) -> None:
        path = Path("docs/zh-CN/sbf.md")
        source = i18n.RepositoryView(use_index=False).read_text(path)
        marker = "ScratchFlowRetainedByteBudget"
        self.assertEqual(source.count(marker), 1)
        broken = source.replace(marker, "", 1)
        errors: list[str] = []
        i18n.validate_sbf_scratch_prose(errors, _OverlayView({path: broken}))
        self.assertEqual(
            errors,
            [f"{path.as_posix()}: scratch policy markers are not co-located"],
        )

    def test_sbf_testing_evidence_requires_accept_reject_counts_together(self) -> None:
        path = Path("docs/zh-CN/testing-details.md")
        source = i18n.RepositoryView(use_index=False).read_text(path)
        marker = "1,399"
        self.assertEqual(source.count(marker), 1)
        broken = source.replace(marker, "", 1)
        errors: list[str] = []
        i18n.validate_sbf_testing_evidence_prose(errors, _OverlayView({path: broken}))
        self.assertEqual(
            errors,
            [
                f"{path.as_posix()}: SBF evidence prose lacks one paragraph with "
                "Agave ownership, fixture identity, and all ELF evidence fields"
            ],
        )

    def test_sbf_execution_matrix_accepts_wrapped_localized_prose_and_rejects_missing_41(
        self,
    ) -> None:
        complete = (
            "508 active `(Version,Opcode)` cases plus 58 boundary cases = 566 "
            "exact execution cases; 1,411 verifier probes and 41-case strict\n"
            "ELF differential remain separate."
        )
        texts = {
            path: complete for path in (*i18n.SBF_GUIDE_DOCS, *i18n.SBF_TESTING_DOCS)
        }
        errors: list[str] = []
        i18n.validate_sbf_execution_matrix_structure(errors, _PathTextView(texts))
        self.assertEqual(errors, [])

        broken_path = i18n.SBF_GUIDE_DOCS[1]
        texts[broken_path] = complete.replace("41-case", "")
        errors = []
        i18n.validate_sbf_execution_matrix_structure(errors, _PathTextView(texts))
        self.assertEqual(
            errors,
            [f"{broken_path.as_posix()}: execution matrix totals are not co-located"],
        )

    def test_sbf_evidence_table_rejects_a_row_after_intervening_prose(self) -> None:
        valid = (
            "| Evidence | Contract |\n"
            "|----------|----------|\n"
            "| First | checked |\n"
            "| Second | checked |\n"
        )
        broken_path = i18n.SBF_GUIDE_DOCS[0]
        texts = {path: valid for path in i18n.SBF_GUIDE_DOCS}
        texts[broken_path] = valid + "\nprose interruption\n\n| Orphan | row |\n"
        errors: list[str] = []
        i18n.validate_sbf_evidence_table_continuity(errors, _PathTextView(texts))
        self.assertEqual(
            errors,
            [
                f"{broken_path.as_posix()}:8: evidence table row is not contiguous "
                "with a Markdown header or preceding row"
            ],
        )

    def test_evm_test_targets_are_derived_from_cmake(self) -> None:
        errors: list[str] = []
        targets = i18n.evm_test_targets(
            errors,
            _TextView(
                "add_neverd_unittest(NeverDEVMOpcodeTests source.cpp)\n"
                "add_neverd_unittest(\n"
                "  NeverDEVMDecoderPropertyTests source.cpp)\n"
            ),
        )

        self.assertEqual(errors, [])
        self.assertEqual(
            targets,
            ("NeverDEVMOpcodeTests", "NeverDEVMDecoderPropertyTests"),
        )

    def test_duplicate_evm_test_target_is_rejected(self) -> None:
        errors: list[str] = []
        targets = i18n.evm_test_targets(
            errors,
            _TextView(
                "add_neverd_unittest(NeverDEVMOpcodeTests one.cpp)\n"
                "add_neverd_unittest(NeverDEVMOpcodeTests two.cpp)\n"
            ),
        )

        self.assertEqual(targets, ("NeverDEVMOpcodeTests",))
        self.assertEqual(
            errors,
            [
                "unittests/evm/CMakeLists.txt: duplicate EVM test targets: "
                "NeverDEVMOpcodeTests"
            ],
        )

    def test_every_testing_locale_requires_literal_git_fetch(self) -> None:
        token = "git fetch"
        testing_paths = (
            Path("docs/testing-details.md"),
            *(Path(f"docs/{locale}/testing-details.md") for locale in i18n.LOCALES),
        )
        self.assertIn(token, i18n.TESTING_REQUIRED_TOKENS)

        base = i18n.RepositoryView(use_index=False)
        for path in testing_paths:
            text = base.read_text(path)
            self.assertIn(token, text)
            errors: list[str] = []
            i18n.validate_matrix(
                errors,
                _OverlayView({path: text.replace(token, "")}),
            )
            with self.subTest(path=path):
                self.assertEqual(
                    errors,
                    [f"{path.as_posix()}: missing required token {token!r}"],
                )

    def test_every_evm_function_scope_locale_carries_selector_constraints(
        self,
    ) -> None:
        guide_paths = (
            Path("docs/evm.md"),
            *(Path(f"docs/{locale}/evm.md") for locale in i18n.LOCALES),
        )
        testing_paths = (
            Path("docs/testing-details.md"),
            *(Path(f"docs/{locale}/testing-details.md") for locale in i18n.LOCALES),
        )
        view = i18n.RepositoryView(use_index=False)

        for token in i18n.EVM_FUNCTION_SCOPE_GUIDE_TOKENS:
            self.assertIn(token, i18n.GUIDE_REQUIRED_TOKENS["evm"])
            for path in guide_paths:
                with self.subTest(path=path, token=token):
                    self.assertIn(token, view.read_text(path))
        for token in i18n.EVM_FUNCTION_SCOPE_TEST_TOKENS:
            self.assertIn(token, i18n.TESTING_REQUIRED_TOKENS)
            for path in testing_paths:
                with self.subTest(path=path, token=token):
                    self.assertIn(token, view.read_text(path))

        for path, token in (
            (guide_paths[0], i18n.EVM_FUNCTION_SCOPE_GUIDE_TOKENS[0]),
            (testing_paths[0], i18n.EVM_FUNCTION_SCOPE_TEST_TOKENS[0]),
        ):
            text = view.read_text(path)
            errors: list[str] = []
            i18n.validate_matrix(
                errors,
                _OverlayView({path: text.replace(token, "", 1)}),
            )
            with self.subTest(path=path, guarded_token=token):
                self.assertEqual(
                    errors,
                    [f"{path.as_posix()}: missing required token {token!r}"],
                )

    def test_every_evm_audit_locale_carries_git_and_allocation_invariants(
        self,
    ) -> None:
        tokens = (
            "bare",
            "authority",
            "local_docs",
            "GIT_CONFIG_NOSYSTEM",
            "GIT_CONFIG_GLOBAL",
            "GIT_CONFIG_*",
            "GIT_*",
            "GIT_ATTR_NOSYSTEM",
            "core.attributesFile",
            "core.hooksPath",
            "objects/info/alternates",
            "refs/replace",
            "GIT_NO_REPLACE_OBJECTS",
            "operation.undefined",
            "HasCost",
            "EVM_GETH_ACTIVE_WITHOUT_COST",
            *i18n.EVM_PUBLIC_BOUNDARY_TOKENS,
            *i18n.EVM_UPSTREAM_CLOSURE_TOKENS,
            *i18n.EVM_LOW_DIAGNOSTIC_TOKENS,
            *i18n.EVM_UPSTREAM_LIVE_RESULT_TOKENS,
            *i18n.EVM_UPSTREAM_SCHEMA3_TOKENS,
            *i18n.EVM_FINAL_RUNTIME_IR_TOKENS,
        )
        for token in tokens:
            self.assertIn(token, i18n.GUIDE_REQUIRED_TOKENS["evm"])
            self.assertIn(token, i18n.TESTING_REQUIRED_TOKENS)

        paths = (
            Path("docs/evm.md"),
            Path("docs/testing-details.md"),
            *(Path(f"docs/{locale}/evm.md") for locale in i18n.LOCALES),
            *(Path(f"docs/{locale}/testing-details.md") for locale in i18n.LOCALES),
        )
        view = i18n.RepositoryView(use_index=False)
        for path in paths:
            text = view.read_text(path)
            for token in tokens:
                with self.subTest(path=path, token=token):
                    self.assertIn(token, text)

        removed_shared_cache = "build/evm-opcode-audit/go-ethereum.git"
        self.assertNotIn(removed_shared_cache, i18n.TESTING_REQUIRED_TOKENS)
        for path in paths:
            with self.subTest(path=path, removed=removed_shared_cache):
                self.assertNotIn(removed_shared_cache, view.read_text(path))

        guarded_path = Path("docs/zh-CN/evm.md")
        guarded_token = "operation.undefined"
        guarded_text = view.read_text(guarded_path)
        errors: list[str] = []
        i18n.validate_matrix(
            errors,
            _OverlayView({guarded_path: guarded_text.replace(guarded_token, "", 1)}),
        )
        self.assertEqual(
            errors,
            [f"{guarded_path.as_posix()}: missing required token {guarded_token!r}"],
        )

    # Headings a reader can write in any script have to slug the same way the
    # links to them are spelled, and a heading inside a sample is not a heading.
    def test_anchors_skip_fenced_samples_and_number_repeated_headings(self) -> None:
        anchors = i18n.markdown_anchors(
            Path("docs/example.md"),
            _TextView(
                "# 概要 / Overview\n"
                "```\n"
                "# not a heading\n"
                "```\n"
                "## Notes\n"
                "## Notes\n"
                '<a id="recovered-facts"></a>\n'
            ),
        )
        self.assertEqual(
            anchors, {"概要-overview", "notes", "notes-1", "recovered-facts"}
        )

    def test_an_unclosed_fence_is_reported_at_the_line_that_opened_it(self) -> None:
        errors: list[str] = []
        i18n.validate_markdown_structure(
            (Path("docs/example.md"),),
            errors,
            _TextView("intro\n\n```bash\nctest --test-dir build\n"),
        )
        self.assertEqual(errors, ["docs/example.md:3: unclosed Markdown fence"])

    # A check nobody runs drifts until it is red for reasons nobody chose, so
    # the workflow's own text is what says this one is still wired in.
    def test_continuous_integration_runs_the_check(self) -> None:
        workflow = (i18n.REPO_ROOT / ".github" / "workflows" / "llvm-style.yml").read_text(
            encoding="utf-8"
        )
        self.assertIn("python -m unittest scripts.tests.test_check_docs_i18n", workflow)
        self.assertIn("python scripts/check_docs_i18n.py", workflow)
        # The style workflow also sees the Markdown-only pushes CI ignores, so
        # running the check in CI again would only repeat it.
        main = (i18n.REPO_ROOT / ".github" / "workflows" / "ci.yml").read_text(
            encoding="utf-8"
        )
        self.assertNotIn('"$PYTHON" scripts/check_docs_i18n.py', main)
        self.assertNotIn("scripts.tests.test_check_docs_i18n", main)


class MarkdownAnchorFenceTests(unittest.TestCase):
    def test_anchors_ignore_shorter_fences_and_nonclosing_fence_lines(self):
        for marker in ("`", "~"):
            with self.subTest(marker=marker):
                sample = (
                    "# Before\n"
                    + marker * 4 + "markdown\n"
                    + marker * 3 + "\n"
                    "# Hidden one\n"
                    '<a id="hidden-anchor"></a>\n'
                    + marker * 4 + "not-a-close\n"
                    "# Hidden two\n"
                    + marker * 5 + "  \n"
                    "# After\n"
                )
                self.assertEqual(
                    i18n.markdown_anchors(Path("docs/example.md"), _TextView(sample)),
                    {"before", "after"},
                )



class MarkdownLinkCacheTests(unittest.TestCase):
    def test_repeated_links_parse_each_destination_only_once_per_check(self):
        source = Path("docs/example.md")
        target = Path("docs/target.md")
        other = Path("docs/other.md")
        view = _PathTextView({
            source: "[first](target.md#heading) [same](target.md#heading) "
                    "[missing](target.md#missing) [other](other.md#section) "
                    "[again](other.md#section)",
            target: "# Heading",
            other: "# Section",
        })
        with patch.object(view, "exists", side_effect=lambda path: path in (source, target, other),
                          create=True), patch.object(
            view, "read_text", wraps=view.read_text
        ) as reads:
            errors = []
            i18n.validate_links((source,), errors, view)
            self.assertEqual(errors, [
                "docs/example.md: missing Markdown anchor 'missing' in docs/target.md"
            ])
            self.assertEqual([call.args[0] for call in reads.call_args_list],
                             [source, target, other])
            # A second invocation has a fresh cache and sees updated documents.
            view._texts[target] = "# Heading\n# Missing"
            reads.reset_mock()
            errors = []
            i18n.validate_links((source,), errors, view)
            self.assertEqual(errors, [])
            self.assertEqual([call.args[0] for call in reads.call_args_list],
                             [source, target, other])


if __name__ == "__main__":
    unittest.main()
