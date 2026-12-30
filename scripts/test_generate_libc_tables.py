#!/usr/bin/env python3
"""Offline tests for the source registry used by the three libc generators."""
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import generate_libc_return_kinds as results
from libc_header_registry import header_groups


class HeaderRegistryTests(unittest.TestCase):
    def test_cxx_header_registry_is_the_source(self):
        routines = results.read_tables()
        self.assertEqual(routines.get("getpid"), "unistd.h")
        self.assertEqual(routines.get("strlen"), "string.h")
        self.assertEqual(routines.get("fopen"), "stdio.h")

    def test_missing_or_empty_groups_abort_generation(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "Example.h").write_text(
                'inline constexpr std::string_view kEmptyHeader = "test.h";\n'
                'inline constexpr std::array kEmptyFunctions = {};\n')
            for entry in ("", "NEVERD_LIBC_HEADER(Missing)",
                          "NEVERD_LIBC_HEADER(Empty)", "OTHER(Example)"):
                (root / "LibCHeaders.def").write_text(entry + "\n")
                with self.subTest(entry=entry), self.assertRaises(ValueError):
                    header_groups(root)

    def test_unrelated_header_cannot_erase_table(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "results.inc"
            output.write_text("previous results")
            with patch.object(results, "declared_results",
                              return_value=({"not_a_libc_function": "int"}, {})), \
                    patch("sys.argv", ["generate", "--output", str(output)]), \
                    self.assertRaises(ValueError):
                results.main()
            self.assertEqual(output.read_text(), "previous results")


if __name__ == "__main__":
    unittest.main()
