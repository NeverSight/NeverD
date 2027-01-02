from __future__ import annotations

import contextlib
import hashlib
import io
import json
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from scripts import check_source_provenance as provenance


class ExternalPolicyTests(unittest.TestCase):
    @staticmethod
    def run_checker(
        root: Path, argv: list[str], environ: dict[str, str]
    ) -> tuple[int, str, str]:
        stdout = io.StringIO()
        stderr = io.StringIO()
        with (
            mock.patch.object(provenance, "REPO_ROOT", root),
            contextlib.redirect_stdout(stdout),
            contextlib.redirect_stderr(stderr),
        ):
            result = provenance.main(argv, environ=environ)
        return result, stdout.getvalue(), stderr.getvalue()

    def test_external_policy_detects_a_configured_term(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory)
            root = base / "repo"
            root.mkdir()
            (root / "sample.cpp").write_text(
                "// example-engine implementation\n", encoding="utf-8"
            )
            policy = base / "policy.json"
            policy.write_text(
                json.dumps(
                    {
                        "schema": 1,
                        "foreign_projects": ["example-engine"],
                    }
                ),
                encoding="utf-8",
            )

            result, _, stderr = self.run_checker(
                root,
                ["sample.cpp"],
                {provenance.EXTERNAL_POLICY_ENV: str(policy)},
            )

        self.assertEqual(result, 1)
        self.assertIn("foreign-project", stderr)
        self.assertNotIn("example-engine", stderr)

    def test_unset_external_policy_uses_only_generic_defaults(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "sample.cpp").write_text(
                "// example-engine implementation\n", encoding="utf-8"
            )

            result, stdout, stderr = self.run_checker(root, ["sample.cpp"], {})

        self.assertEqual(result, 0)
        self.assertIn("source provenance check passed", stdout)
        self.assertEqual(stderr, "")

    def test_missing_external_policy_fails_closed_without_echoing_its_path(
        self,
    ) -> None:
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory)
            root = base / "repo"
            root.mkdir()
            (root / "sample.cpp").write_text("int value;\n", encoding="utf-8")
            missing = base / "confidential-policy.json"

            result, stdout, stderr = self.run_checker(
                root,
                ["sample.cpp"],
                {provenance.EXTERNAL_POLICY_ENV: str(missing)},
            )

        self.assertEqual(result, 2)
        self.assertEqual(stdout, "")
        self.assertIn("source provenance policy", stderr)
        self.assertNotIn(str(missing), stderr)

    def test_malformed_external_policy_fails_closed(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory)
            root = base / "repo"
            root.mkdir()
            (root / "sample.cpp").write_text("int value;\n", encoding="utf-8")
            policy = base / "policy.json"
            policy.write_text('{"schema": 1,', encoding="utf-8")

            result, stdout, stderr = self.run_checker(
                root,
                ["sample.cpp"],
                {provenance.EXTERNAL_POLICY_ENV: str(policy)},
            )

        self.assertEqual(result, 2)
        self.assertEqual(stdout, "")
        self.assertIn("valid UTF-8 JSON", stderr)

    def test_invalid_external_policy_shapes_fail_closed(self) -> None:
        invalid_documents = (
            [],
            {},
            {"schema": False, "foreign_projects": ["example-engine"]},
            {"schema": 2, "foreign_projects": ["example-engine"]},
            {"schema": 1, "unsupported": ["example-engine"]},
            {"schema": 1, "foreign_projects": "example-engine"},
            {"schema": 1, "foreign_projects": [" example-engine"]},
            {"schema": 1, "foreign_projects": ["three token phrase"]},
            {
                "schema": 1,
                "foreign_projects": ["example-engine"],
                "foreign_terminology": ["EXAMPLE-ENGINE"],
            },
            {"schema": 1, "foreign_projects": []},
        )

        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory)
            root = base / "repo"
            root.mkdir()
            (root / "sample.cpp").write_text("int value;\n", encoding="utf-8")
            policy = base / "policy.json"

            for document in invalid_documents:
                with self.subTest(document=document):
                    policy.write_text(json.dumps(document), encoding="utf-8")
                    result, stdout, stderr = self.run_checker(
                        root,
                        ["sample.cpp"],
                        {provenance.EXTERNAL_POLICY_ENV: str(policy)},
                    )
                    self.assertEqual(result, 2)
                    self.assertEqual(stdout, "")
                    self.assertIn("source provenance policy", stderr)

    def test_policy_file_inside_repository_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "sample.cpp").write_text("int value;\n", encoding="utf-8")
            policy = root / "policy.json"
            policy.write_text(
                json.dumps({"schema": 1, "foreign_projects": ["example-engine"]}),
                encoding="utf-8",
            )

            result, stdout, stderr = self.run_checker(
                root,
                ["sample.cpp"],
                {provenance.EXTERNAL_POLICY_ENV: str(policy)},
            )

        self.assertEqual(result, 2)
        self.assertEqual(stdout, "")
        self.assertIn("outside the repository", stderr)
        self.assertNotIn(str(policy), stderr)

    def test_non_utf8_external_policy_fails_closed(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory)
            root = base / "repo"
            root.mkdir()
            (root / "sample.cpp").write_text("int value;\n", encoding="utf-8")
            policy = base / "policy.json"
            policy.write_bytes(b"\xff")

            result, stdout, stderr = self.run_checker(
                root,
                ["sample.cpp"],
                {provenance.EXTERNAL_POLICY_ENV: str(policy)},
            )

        self.assertEqual(result, 2)
        self.assertEqual(stdout, "")
        self.assertIn("valid UTF-8 JSON", stderr)


class ProvenanceScanTests(unittest.TestCase):
    """The checker has to be trusted before its verdict is worth anything.

    Both directions matter and they fail differently.  A miss lets a leak
    through quietly; a false positive gets the whole check switched off by the
    next person it inconveniences, which is worse because it looks like nothing
    is wrong.
    """

    @staticmethod
    def term_rule(name: str, term: str) -> provenance.Rule:
        return provenance.Rule(
            name=name,
            explanation="test policy term",
            terms=frozenset({term.casefold()}),
        )

    def scan(
        self,
        name: str,
        text: str,
        rules: tuple[provenance.Rule, ...] | None = None,
    ) -> list[str]:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
            with mock.patch.object(provenance, "REPO_ROOT", root):
                if rules is None:
                    return provenance.scan([name])
                return provenance.scan([name], rules)

    def test_catches_a_developer_path(self) -> None:
        findings = self.scan("a.cpp", "// see /Users/someone/notes.txt\n")
        self.assertEqual(len(findings), 1)
        self.assertIn("private-path", findings[0])

    def test_catches_a_unicode_developer_path(self) -> None:
        findings = self.scan("a.cpp", "// see /Users/张三/notes.txt\n")
        self.assertEqual(len(findings), 1)
        self.assertIn("private-path", findings[0])

    def test_expanded_home_paths_are_not_private_literals(self) -> None:
        self.assertEqual(self.scan("a.sh", 'dscl . -read "/Users/$login_user"\n'), [])
        self.assertEqual(self.scan("a.bat", "echo C:\\Users\\%USERNAME%\n"), [])

    def test_installer_lookup_does_not_exempt_literal_home_paths(self) -> None:
        lookup = 'dscl . -read "/Users/$login_user" UserShell\n'
        self.assertEqual(self.scan("install.sh", lookup), [])
        findings = self.scan("install.sh", lookup + "cd /Users/someone/project\n")
        self.assertEqual(len(findings), 1)
        self.assertIn("private-path", findings[0])

    def test_catches_a_directory_kept_out_of_the_repository(self) -> None:
        rule = self.term_rule("private-path", "private_workspace")
        findings = self.scan("a.md", "read private_workspace/design.md\n", (rule,))
        self.assertEqual(len(findings), 1)
        self.assertIn("private-path", findings[0])

    def test_catches_an_unattributed_project_name(self) -> None:
        rule = self.term_rule("foreign-project", "example-engine")
        findings = self.scan("a.cpp", "// the way example-engine does it\n", (rule,))
        self.assertEqual(len(findings), 1)
        self.assertIn("foreign-project", findings[0])

    def test_non_latin_text_does_not_hide_a_project_name(self) -> None:
        rule = self.term_rule("foreign-project", "example-engine")
        findings = self.scan("a.cpp", "// example-engine을 사용\n", (rule,))
        self.assertEqual(len(findings), 1)
        self.assertIn("foreign-project", findings[0])

    def test_scans_assembly_and_typescript_sources(self) -> None:
        self.assertEqual(len(self.scan("a.s", "/Users/someone/input\n")), 1)
        self.assertEqual(len(self.scan("a.ts", "/Users/someone/input\n")), 1)

    def test_catches_borrowed_terminology(self) -> None:
        rule = self.term_rule("foreign-terminology", "borrowed-node")
        findings = self.scan(
            "a.h", "/// each borrowed-node is addressed by byte\n", (rule,)
        )
        self.assertEqual(len(findings), 1)
        self.assertIn("foreign-terminology", findings[0])

    def test_leaves_ordinary_english_alone(self) -> None:
        # Every line here tripped an earlier draft of the patterns.  "reported
        # from" and "exported from" contain a shorter suspicious phrase;
        # "derived from" is how anyone describes a computed value.  A checker
        # that flags these is a checker nobody runs twice.
        self.assertEqual(
            self.scan(
                "a.cpp",
                "// a failure reported from several worker threads\n"
                "// a descriptor imported from libobjc\n"
                "// helpers not exported from neverd_shared\n"
                "// run setup-codex-hook.sh first\n"
                "// the address derived from the frame pointer\n",
            ),
            [],
        )

    def test_honours_a_reviewed_allowance(self) -> None:
        rule = self.term_rule("foreign-project", "example-engine")
        allowed = provenance.Allowance(
            path="docs/*.md", rule="foreign-project", reason="reviewed"
        )
        with mock.patch.object(provenance, "ALLOWED", (allowed,)):
            self.assertEqual(self.scan("docs/x.md", "example-engine\n", (rule,)), [])
            # The allowance names one rule, and says nothing about the others.
            self.assertEqual(len(self.scan("docs/x.md", "/Users/someone\n")), 1)

    def test_node_license_keeps_its_upstream_attribution(self) -> None:
        notice = "Adapted from SES/Caja - Copyright (C) 2011 Google Inc.\n"
        self.assertEqual(self.scan("LICENSES/node/LICENSE", notice), [])
        for path in (
            "LICENSES/node/LICENSE.md",
            "LICENSES/other/LICENSE",
            "LICENSES/node/source.cpp",
            "lib/node/source.cpp",
        ):
            with self.subTest(path=path):
                findings = self.scan(path, notice)
                self.assertEqual(len(findings), 1)
                self.assertIn("provenance-phrase", findings[0])

    def test_3dnow_fixture_attribution_allowance_is_scoped(self) -> None:
        path = "unittests/fixtures/x86/3dnow-context/README.md"
        notice = "The bootstrap files are adapted from NeverC.\n"
        self.assertEqual(self.scan(path, notice), [])
        for other in (
            "unittests/fixtures/x86/3dnow-context/guest.c",
            "unittests/fixtures/x86/other/README.md",
            "lib/3dnow.cpp",
        ):
            with self.subTest(path=other):
                findings = self.scan(other, notice)
                self.assertEqual(len(findings), 1)
                self.assertIn("provenance-phrase", findings[0])
        findings = self.scan(path, "/Users/someone/notes.txt\n")
        self.assertEqual(len(findings), 1)
        self.assertIn("private-path", findings[0])
        rule = self.term_rule("foreign-project", "example-engine")
        findings = self.scan(path, "example-engine\n", (rule,))
        self.assertEqual(len(findings), 1)
        self.assertIn("foreign-project", findings[0])

    def test_node_license_allowance_keeps_other_rules_active(self) -> None:
        path = "LICENSES/node/LICENSE"
        findings = self.scan(path, "/Users/someone/notes.txt\n")
        self.assertEqual(len(findings), 1)
        self.assertIn("private-path", findings[0])
        for name in ("private-path", "foreign-project", "foreign-terminology"):
            with self.subTest(rule=name):
                rule = self.term_rule(name, "example-engine")
                findings = self.scan(path, "example-engine\n", (rule,))
                self.assertEqual(len(findings), 1)
                self.assertIn(name, findings[0])

    def test_fixture_attribution_allowance_is_scoped_to_its_notice_and_rule(self) -> None:
        path = "unittests/fixtures/x86/3dnow-context/README.md"
        notice = "The bootstrap files are adapted from NeverC's pinned fixture.\n"
        self.assertEqual(self.scan(path, notice), [])
        for other in (
            "unittests/fixtures/x86/3dnow-context/guest.c",
            "unittests/fixtures/x86/another-context/README.md",
        ):
            with self.subTest(path=other):
                findings = self.scan(other, notice)
                self.assertEqual(len(findings), 1)
                self.assertIn("provenance-phrase", findings[0])
        findings = self.scan(path, "/Users/someone/notes.txt\n")
        self.assertEqual(len(findings), 1)
        self.assertIn("private-path", findings[0])
        for name in ("private-path", "foreign-project", "foreign-terminology"):
            with self.subTest(rule=name):
                rule = self.term_rule(name, "example-engine")
                findings = self.scan(path, "example-engine\n", (rule,))
                self.assertEqual(len(findings), 1)
                self.assertIn(name, findings[0])

    def test_skips_files_it_cannot_read_as_text(self) -> None:
        rule = self.term_rule("foreign-project", "example-engine")
        self.assertEqual(self.scan("a.png", "example-engine\n", (rule,)), [])

    def test_node_license_attribution_stays_scoped_to_the_notice(self) -> None:
        line = "Adapted from SES/Caja - Copyright (C) 2011 Google Inc.\n"
        self.assertEqual(self.scan("LICENSES/node/LICENSE", line), [])
        for path in ("lib/node.cpp", "LICENSES/other/LICENSE"):
            self.assertEqual(len(self.scan(path, line)), 1)
        self.assertEqual(
            len(self.scan("LICENSES/node/LICENSE", "/Users/someone\n")), 1
        )

    def test_exempts_itself_and_its_own_tests(self) -> None:
        # Both files necessarily contain examples of what is being looked for,
        # so a check that scanned them could never pass.
        self.assertIn("scripts/check_source_provenance.py", provenance.EXEMPT)
        self.assertIn(
            "scripts/tests/test_check_source_provenance.py", provenance.EXEMPT
        )


class ReviewedRunnerHistoryTests(unittest.TestCase):
    PATH = "scripts/tests/test_first_fatal_snapshots.py"
    ADDED = "db077ee2cb8a5fbb8d9431a3e385fbebfc47e4f1"
    REMOVED = "322dc95d96133313c55f6782cb1ac65e1290ac62"
    LINE = (
        '            command = ["/home/runner/work/NeverD/NeverD/'
        'build-ci/bin/NeverDSemanticTests",'
    )

    @classmethod
    def patch(cls, sign: str, line: str | None = None) -> str:
        return (
            f"diff --git a/{cls.PATH} b/{cls.PATH}\n"
            f"--- a/{cls.PATH}\n+++ b/{cls.PATH}\n@@ -33 +33 @@\n"
            f"{sign}{cls.LINE if line is None else line}\n"
        )

    def test_reviewed_added_and_deleted_history_use_the_full_commit(self) -> None:
        for commit, sign in ((self.ADDED, "+"), (self.REMOVED, "-")):
            with self.subTest(commit=commit), mock.patch.object(
                provenance, "_git_output",
                side_effect=[
                    commit + "\n", commit + " " + "0" * 40 + "\n",
                    self.PATH + "\0", self.patch(sign),
                ],
            ) as read:
                self.assertEqual(provenance.scan_recent_history(1), [])
                self.assertEqual(read.call_args_list[0].args[0],
                                 ["rev-list", "--max-count", "1", "HEAD"])
                self.assertIn(commit, read.call_args_list[-1].args[0])

    def test_current_source_and_worktree_deletions_remain_findings(self) -> None:
        self.assertEqual(len(provenance._scan_text(
            self.PATH, self.LINE, provenance.RULES)), 1)
        with mock.patch.object(
            provenance, "_git_output",
            side_effect=[self.PATH + "\0", self.patch("-")],
        ):
            self.assertEqual(len(provenance.scan_worktree_patch()), 1)

    def test_display_label_cannot_grant_a_history_allowance(self) -> None:
        self.assertEqual(len(provenance._scan_patch_set(
            [self.PATH], self.patch("+"), self.ADDED[:12], provenance.RULES,
            deleted_only=False)), 1)
        self.assertEqual(len(provenance._scan_text(
            self.PATH, self.LINE, provenance.RULES,
            display_name=self.PATH + "@" + self.ADDED[:12])), 1)

    def test_other_or_abbreviated_commits_cannot_reintroduce_the_line(self) -> None:
        for commit in ("0" * 40, self.ADDED[:12], self.REMOVED[:12],
                       self.ADDED[:-1] + "0"):
            with self.subTest(commit=commit):
                self.assertEqual(len(provenance._scan_patch_set(
                    [self.PATH], self.patch("+"), self.ADDED[:12],
                    provenance.RULES, deleted_only=False,
                    history_commit=commit)), 1)

    def test_only_the_exact_path_and_line_are_reviewed(self) -> None:
        cases = (
            ("scripts/tests/other.py", self.LINE),
            ("copy/" + self.PATH, self.LINE),
            (self.PATH, self.LINE.replace("/home/runner/", "/home/someone/")),
            (self.PATH, self.LINE.replace("NeverDSemanticTests", "OtherTests")),
            (self.PATH, self.LINE + " # /Users/someone/notes.txt"),
            (self.PATH, self.LINE.lstrip()),
        )
        for path, line in cases:
            with self.subTest(path=path, line=line):
                self.assertEqual(len(provenance._scan_text(
                    path, line, provenance.RULES,
                    history_commit=self.ADDED)), 1)

    def test_external_policy_terms_are_not_overridden_by_history_review(self) -> None:
        for name in ("private-path", "foreign-project", "foreign-terminology"):
            rule = ProvenanceScanTests.term_rule(name, "runner")
            with self.subTest(rule=name):
                findings = provenance._scan_text(
                    self.PATH, self.LINE, (*provenance.RULES, rule),
                    history_commit=self.ADDED)
                self.assertEqual(len(findings), 1)
                self.assertIn(name, findings[0])

    def test_another_private_path_in_the_same_patch_remains_a_finding(self) -> None:
        patch = self.patch("+") + "+# /Users/someone/notes.txt\n"
        findings = provenance._scan_patch_set(
            [self.PATH], patch, self.ADDED[:12], provenance.RULES,
            deleted_only=False, history_commit=self.ADDED)
        self.assertEqual(len(findings), 1)
        self.assertIn("private-path", findings[0])


class ReviewedDigestHistoryTests(unittest.TestCase):
    PATH = "docs/benchmarks/reviewed.json"
    COMMIT = "1234567890abcdef" * 2 + "12345678"
    LINE = '  "path": "/Users/example/checkout/build/program",'

    def setUp(self) -> None:
        allowance = provenance.HistoryAllowance(
            path=self.PATH, rule="private-path",
            commits=frozenset({self.COMMIT}), line="",
            reason="An exact reviewed historical publication cleanup.",
            line_sha256=frozenset({hashlib.sha256(self.LINE.encode()).hexdigest()}),
        )
        patch = mock.patch.object(provenance, "HISTORY_ALLOWED", (allowance,))
        patch.start()
        self.addCleanup(patch.stop)

    def test_exact_digest_allows_only_the_reviewed_history_line(self) -> None:
        self.assertEqual(provenance._scan_text(
            self.PATH, self.LINE, provenance.RULES,
            history_commit=self.COMMIT), [])
        for path, line, commit in (
            (self.PATH, self.LINE, None),
            (self.PATH, self.LINE, self.COMMIT[:12]),
            (self.PATH, self.LINE, "0" * 40),
            (self.PATH, self.LINE + " ", self.COMMIT),
            (self.PATH, self.LINE.replace("program", "another"), self.COMMIT),
            ("copy/" + self.PATH, self.LINE, self.COMMIT),
        ):
            with self.subTest(path=path, line=line, commit=commit):
                self.assertEqual(len(provenance._scan_text(
                    path, line, provenance.RULES, history_commit=commit)), 1)

    def test_digest_does_not_override_external_policy_or_adjacent_lines(self) -> None:
        rule = ProvenanceScanTests.term_rule("private-path", "checkout")
        findings = provenance._scan_text(
            self.PATH, self.LINE, (*provenance.RULES, rule),
            history_commit=self.COMMIT)
        self.assertEqual(len(findings), 1)
        text = self.LINE + '\n  "other": "/Users/example/other",'
        self.assertEqual(len(provenance._scan_text(
            self.PATH, text, provenance.RULES, history_commit=self.COMMIT)), 1)


class ReviewedBenchmarkRedactionTests(unittest.TestCase):
    PATH = 'docs/benchmarks/2026-10-05-arm64-hvf-completion-atomic.json'
    REMOVED = 'ac78f59c2bf2bf75d734f5ef8ca35a8e8093c120'
    LINE = '      "path": "/Users/gmh/.codex/worktrees/hvf-native-verification-docs/NeverD/build-hvf-arm64/phase-costs/baseline",'

    def test_only_reviewed_commit_path_and_line_are_exempt(self) -> None:
        self.assertEqual(provenance._scan_text(
            self.PATH, self.LINE, provenance.RULES,
            history_commit=self.REMOVED), [])
        cases = (
            (self.PATH, self.LINE, None),
            (self.PATH, self.LINE, "0" * 40),
            (self.PATH, self.LINE, self.REMOVED[:12]),
            ("docs/benchmarks/other.json", self.LINE, self.REMOVED),
            (self.PATH, self.LINE + " extra", self.REMOVED),
            (self.PATH, self.LINE.lstrip(), self.REMOVED),
        )
        for path, line, commit in cases:
            with self.subTest(path=path, line=line, commit=commit):
                self.assertEqual(len(provenance._scan_text(
                    path, line, provenance.RULES,
                    history_commit=commit)), 1)

    def test_external_policy_still_applies_to_redacted_history(self) -> None:
        rule = ProvenanceScanTests.term_rule("private-path", "baseline")
        findings = provenance._scan_text(
            self.PATH, self.LINE, (*provenance.RULES, rule),
            history_commit=self.REMOVED)
        self.assertEqual(len(findings), 1)


class ReviewedFpremHistoryTests(unittest.TestCase):
    PATH = "unittests/semantic/x86/X86_X87TranscendentalRTTests.cpp"
    REMOVED = "4fa1b1f9b384a24335828131150b285667c2d7cc"
    LINE = "// Adapted from Packmad's MIT-licensed fprem-anti-emulation, revision"

    def test_reviewed_deletion_uses_the_full_commit(self) -> None:
        patch = (
            f"diff --git a/{self.PATH} b/{self.PATH}\n"
            f"--- a/{self.PATH}\n+++ b/{self.PATH}\n@@ -168 +168 @@\n"
            f"-{self.LINE}\n"
            "+// Operand construction and status checks use the pinned source.\n"
        )
        with mock.patch.object(
            provenance, "_git_output",
            side_effect=[
                self.REMOVED + "\n", self.REMOVED + " " + "0" * 40 + "\n",
                self.PATH + "\0", patch,
            ],
        ):
            self.assertEqual(provenance.scan_recent_history(1), [])

    def test_only_the_reviewed_history_path_commit_and_line_are_exempt(self) -> None:
        cases = (
            (self.PATH, self.LINE, None),
            (self.PATH, self.LINE, "0" * 40),
            (self.PATH, self.LINE, self.REMOVED[:12]),
            (self.PATH, self.LINE, self.REMOVED[:-1] + "0"),
            ("unittests/semantic/x86/other.cpp", self.LINE, self.REMOVED),
            (self.PATH, self.LINE + " extra text", self.REMOVED),
            (self.PATH, self.LINE.replace("Packmad", "another author"),
             self.REMOVED),
        )
        for path, line, commit in cases:
            with self.subTest(path=path, line=line, commit=commit):
                findings = provenance._scan_text(
                    path, line, provenance.RULES, history_commit=commit)
                self.assertEqual(len(findings), 1)
                self.assertIn("provenance-phrase", findings[0])

    def test_external_policy_is_not_overridden(self) -> None:
        rule = ProvenanceScanTests.term_rule("provenance-phrase", "Packmad")
        findings = provenance._scan_text(
            self.PATH, self.LINE, (*provenance.RULES, rule),
            history_commit=self.REMOVED)
        self.assertEqual(len(findings), 1)
        self.assertIn("provenance-phrase", findings[0])


class CollabPrivatePathFixtureTests(unittest.TestCase):
    PATH = "tools/neverd-collab/tests/Agents.py"
    ADDED = "2ebad180f34951dc12b70e4f0fc3992d6a7943ec"
    LINES = (
        '                answer("result", "Read /Users/example/private.txt"),',
        '            self.assertFalse(action(c, "agentStart", objective="/home/test/secret.txt"))',
    )

    def test_reviewed_model_reply_and_rejected_objective(self) -> None:
        source = (provenance.REPO_ROOT / self.PATH).read_text(encoding="utf-8")
        for line in self.LINES:
            self.assertIn(line, source.splitlines())
            for commit in (None, self.ADDED):
                with self.subTest(line=line, commit=commit):
                    self.assertEqual(provenance._scan_text(
                        self.PATH, line, provenance.RULES, history_commit=commit), [])

    def test_other_paths_lines_commits_and_external_policy_still_report(self) -> None:
        external = ProvenanceScanTests.term_rule("private-path", "txt")
        for line in self.LINES:
            for commit in (None, self.ADDED):
                for path, text in (
                    ("tools/neverd-collab/tests/Collab.py", line),
                    (self.PATH, line.replace(".txt", ".log")),
                    (self.PATH, line + "\n# /home/example/other.txt"),
                ):
                    with self.subTest(path=path, text=text, commit=commit):
                        self.assertEqual(len(provenance._scan_text(
                            path, text, provenance.RULES, history_commit=commit)), 1)
                self.assertEqual(len(provenance._scan_text(
                    self.PATH, line, (external,), history_commit=commit)), 1)
            for commit in (self.ADDED[:12], "0" * 40):
                self.assertEqual(len(provenance._scan_text(
                    self.PATH, line, provenance.RULES, history_commit=commit)), 1)


class CollabAttributionTests(unittest.TestCase):
    ADDED = "093cddbea4126e98ff81b89c394bfd17817385ac"
    CREDITS = (
        ("tools/neverd-collab/NOTICE",
         "Adapted from huggingface/msgboard by Hugging Face and contributors:"),
        ("tools/neverd-collab/src/accounts.rs",
         "// Adapted from msgboard auth.py and store.py (Apache-2.0); see NOTICE."),
    )

    def test_current_credits_and_original_commit_are_reviewed(self) -> None:
        for path, line in self.CREDITS:
            text = (provenance.REPO_ROOT / path).read_text(encoding="utf-8")
            self.assertIn(line, text.splitlines())
            for commit in (None, self.ADDED):
                with self.subTest(path=path, commit=commit):
                    self.assertEqual(provenance._scan_text(
                        path, line, provenance.RULES, history_commit=commit), [])

    def test_scope_is_exact_and_does_not_override_external_policy(self) -> None:
        external = ProvenanceScanTests.term_rule("provenance-phrase", "msgboard")
        for path, line in self.CREDITS:
            for commit in (None, self.ADDED):
                for name, text in (
                    ("tools/neverd-collab/src/other.rs", line),
                    (path, line + "!"),
                    (path, line + "\n// Adapted from another project"),
                ):
                    with self.subTest(path=name, text=text, commit=commit):
                        self.assertEqual(len(provenance._scan_text(
                            name, text, provenance.RULES, history_commit=commit)), 1)
                self.assertEqual(len(provenance._scan_text(
                    path, line, (external,), history_commit=commit)), 1)
            for commit in (self.ADDED[:12], "0" * 40):
                self.assertEqual(len(provenance._scan_text(
                    path, line, provenance.RULES, history_commit=commit)), 1)


class ReviewedCreditsAndFixturesTests(unittest.TestCase):
    PLUGIN_MOVE = "509ffe43cfd791371e07bbe7b8c7bbfb0fe0d64e"
    CASES = (
        ("plugins/architectures/zenella/decoder/prezen_core.py", PLUGIN_MOVE,
         "provenance-phrase", "triad",
         "# The triad de-obfuscation (deobfuscate_triad / obfuscate_triad) is a port of"),
        ("plugins/architectures/zenella/zenella.py", PLUGIN_MOVE,
         "provenance-phrase", "Kaya",
         '"""Read-only AMD update views for NeverD, inspired by Kaya Ercihan\'s Zenella.'),
        ("tools/neverd-collab/tests/Agents.py", "8ee249b718d49b0173c1aceeeec79f47c4d44908",
         "private-path", "user",
         '            action(a, "agentStart", objective="/home/user/key", direct=True)'),
        ("tools/neverd-gui/tests/AppearanceTests.cpp", "7bc918904671406616b515158998b85f21ae64c9",
         "private-path", "studio",
         '        QStringLiteral("/Users/studio/Canvas/Gallery & Notes.pdb");'),
    )

    def test_current_lines_and_their_introducing_commits(self) -> None:
        for path, added, _, _, line in self.CASES:
            source = (provenance.REPO_ROOT / path).read_text(encoding="utf-8")
            self.assertIn(line, source.splitlines())
            for commit in (None, added):
                with self.subTest(path=path, commit=commit):
                    self.assertEqual(provenance._scan_text(
                        path, line, provenance.RULES, history_commit=commit), [])

    def test_plugin_credits_still_identify_the_sources(self) -> None:
        plugin = provenance.REPO_ROOT / "plugins/architectures/zenella"
        decoder = (plugin / "decoder/prezen_core.py").read_text(encoding="utf-8")
        self.assertIn("amd-ucode-patch src/amd_ucode_patch/utils/triad_obfuscation.py", decoder)
        self.assertIn("https://github.com/amd-zenith/amd-ucode-patch", decoder)
        self.assertIn("GPL-2.0-or-later", decoder)
        revision = "687d821f7670761a7512ee3bbe2d5e51b849a8d5"
        self.assertIn(revision, (plugin / "zenella.py").read_text(encoding="utf-8"))
        self.assertIn("https://github.com/amd-zenith/zenella/tree/" + revision,
                      (plugin / "NOTICE").read_text(encoding="utf-8"))

    def test_review_does_not_cover_other_lines_paths_commits_or_external_rules(self) -> None:
        for path, added, rule, term, line in self.CASES:
            external = ProvenanceScanTests.term_rule(rule, term)
            for commit in (None, added):
                with self.subTest(path=path, commit=commit):
                    for name, text in (("other/" + path, line),
                                       (path, line.replace(term, "changed"))):
                        self.assertEqual(len(provenance._scan_text(
                            name, text, provenance.RULES, history_commit=commit)), 1)
                    self.assertEqual(len(provenance._scan_text(
                        path, line, (external,), history_commit=commit)), 1)
            for other in (added[:12], "0" * 40):
                with self.subTest(path=path, commit=other):
                    self.assertEqual(len(provenance._scan_text(
                        path, line, provenance.RULES, history_commit=other)), 1)


class ProvenanceOfThisRepositoryTests(unittest.TestCase):
    def test_node_license_credit_does_not_exempt_implementation_claims(self) -> None:
        line = "Adapted from SES/Caja - Copyright (C) 2011 Google Inc."
        self.assertEqual(provenance._scan_text(
            "LICENSES/node/LICENSE", line, provenance.RULES), [])
        self.assertTrue(provenance._scan_text(
            "lib/node.cpp", line, provenance.RULES))

    @staticmethod
    def commit(root: Path, message: str) -> None:
        subprocess.run(
            (
                "git",
                "-c",
                "user.name=NeverD Test",
                "-c",
                "user.email=test@example.invalid",
                "commit",
                "-q",
                "-m",
                message,
            ),
            cwd=root,
            check=True,
        )

    def test_worktree_inventory_includes_untracked_but_not_ignored_files(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            subprocess.run(("git", "init", "-q"), cwd=root, check=True)
            (root / ".gitignore").write_text("ignored.cpp\n", encoding="utf-8")
            (root / "tracked.cpp").write_text("tracked\n", encoding="utf-8")
            (root / "pending.cpp").write_text("pending\n", encoding="utf-8")
            (root / "ignored.cpp").write_text("ignored\n", encoding="utf-8")
            subprocess.run(
                ("git", "add", ".gitignore", "tracked.cpp"), cwd=root, check=True
            )

            with mock.patch.object(provenance, "REPO_ROOT", root):
                paths = provenance.worktree_files()

            self.assertIn(".gitignore", paths)
            self.assertIn("tracked.cpp", paths)
            self.assertIn("pending.cpp", paths)
            self.assertNotIn("ignored.cpp", paths)

    def test_worktree_patch_scans_deleted_lines(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            subprocess.run(("git", "init", "-q"), cwd=root, check=True)
            path = root / "source.cpp"
            path.write_text("// private-token\n", encoding="utf-8")
            subprocess.run(("git", "add", "source.cpp"), cwd=root, check=True)
            self.commit(root, "initial")
            path.write_text("int value;\n", encoding="utf-8")
            rule = ProvenanceScanTests.term_rule("private-path", "private-token")

            with mock.patch.object(provenance, "REPO_ROOT", root):
                findings = provenance.scan_worktree_patch((rule,))

            self.assertEqual(len(findings), 1)
            self.assertIn("source.cpp@worktree-deletion", findings[0])

    def test_recent_history_scans_content_removed_by_a_commit(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            subprocess.run(("git", "init", "-q"), cwd=root, check=True)
            path = root / "source.cpp"
            path.write_text("// private-token\n", encoding="utf-8")
            subprocess.run(("git", "add", "source.cpp"), cwd=root, check=True)
            self.commit(root, "initial")
            path.write_text("int value;\n", encoding="utf-8")
            subprocess.run(("git", "add", "source.cpp"), cwd=root, check=True)
            self.commit(root, "remove private text")
            rule = ProvenanceScanTests.term_rule("private-path", "private-token")

            with mock.patch.object(provenance, "REPO_ROOT", root):
                findings = provenance.scan_recent_history(1, (rule,))

            self.assertEqual(len(findings), 1)
            self.assertIn("source.cpp@", findings[0])

    def test_git_output_decodes_patches_as_utf8(self) -> None:
        with mock.patch.object(provenance.subprocess, "run") as run:
            run.return_value = mock.Mock(stdout="diff --git a/docs/老.md b/docs/老.md\n")
            text = provenance._git_output(["show", "HEAD"])
        self.assertIn("老", text)
        self.assertEqual(run.call_args.kwargs["encoding"], "utf-8")

    def test_gitlink_changes_keep_source_patch_inventory_consistent(self) -> None:
        for ignore in ("all", "none"):
            with self.subTest(ignore=ignore), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                subprocess.run(("git", "init", "-q"), cwd=root, check=True)
                subprocess.run(
                    ("git", "config", "diff.ignoreSubmodules", ignore),
                    cwd=root, check=True,
                )
                path = root / "source.cpp"
                path.write_text("// private-token\n", encoding="utf-8")
                subprocess.run(("git", "add", "source.cpp"), cwd=root, check=True)
                self.commit(root, "initial source")
                target = subprocess.check_output(
                    ("git", "rev-parse", "HEAD"), cwd=root, text=True,
                ).strip()
                path.write_text("int value;\n", encoding="utf-8")
                subprocess.run(("git", "add", "source.cpp"), cwd=root, check=True)
                # A gitlink needs only a commit identity; no external checkout
                # or network is required to exercise Git's two diff surfaces.
                subprocess.run(
                    ("git", "update-index", "--add", "--cacheinfo",
                     f"160000,{target},dependency"), cwd=root, check=True,
                )
                rule = ProvenanceScanTests.term_rule("private-path", "private-token")
                with mock.patch.object(provenance, "REPO_ROOT", root):
                    pending = provenance.scan_worktree_patch((rule,))
                    self.commit(root, "source cleanup and dependency")
                    historical = provenance.scan_recent_history(1, (rule,))
                for findings in (pending, historical):
                    self.assertEqual(len(findings), 1)
                    self.assertIn("source.cpp@", findings[0])

    def test_recent_history_reads_a_cjk_patch(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            subprocess.run(("git", "init", "-q"), cwd=root, check=True)
            path = root / "note.md"
            path.write_text("老\n", encoding="utf-8")
            subprocess.run(("git", "add", "note.md"), cwd=root, check=True)
            self.commit(root, "add cjk")
            rule = ProvenanceScanTests.term_rule("private-path", "private-token")

            with mock.patch.object(provenance, "REPO_ROOT", root):
                findings = provenance.scan_recent_history(1, (rule,))

            self.assertEqual(findings, [])

    def test_recent_history_skips_a_merge_commit(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            subprocess.run(("git", "init", "-q", "-b", "main"), cwd=root, check=True)
            (root / "base.cpp").write_text("int base;\n", encoding="utf-8")
            subprocess.run(("git", "add", "base.cpp"), cwd=root, check=True)
            self.commit(root, "base")
            subprocess.run(("git", "checkout", "-q", "-b", "feature"), cwd=root, check=True)
            (root / "feature.cpp").write_text("int feature;\n", encoding="utf-8")
            subprocess.run(("git", "add", "feature.cpp"), cwd=root, check=True)
            self.commit(root, "feature")
            subprocess.run(("git", "checkout", "-q", "main"), cwd=root, check=True)
            (root / "main.cpp").write_text("int mainline;\n", encoding="utf-8")
            subprocess.run(("git", "add", "main.cpp"), cwd=root, check=True)
            self.commit(root, "mainline")
            subprocess.run(
                (
                    "git",
                    "-c",
                    "user.name=NeverD Test",
                    "-c",
                    "user.email=test@example.invalid",
                    "merge",
                    "-q",
                    "--no-ff",
                    "-m",
                    "merge feature",
                    "feature",
                ),
                cwd=root,
                check=True,
            )
            rule = ProvenanceScanTests.term_rule("private-path", "private-token")

            with mock.patch.object(provenance, "REPO_ROOT", root):
                findings = provenance.scan_recent_history(1, (rule,))

            self.assertEqual(findings, [])

    def test_ci_fetches_and_scans_recent_history(self) -> None:
        workflow = (provenance.REPO_ROOT / ".github/workflows/ci.yml").read_text(
            encoding="utf-8"
        )
        self.assertIn("fetch-depth: 32", workflow)
        self.assertIn(
            "scripts/check_source_provenance.py --history-commits 16", workflow
        )


if __name__ == "__main__":
    unittest.main()
