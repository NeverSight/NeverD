"""Tests for the include-path migration utility."""
from __future__ import annotations

import contextlib
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

from scripts import rewrite_include_paths as rewrite


class RewriteIncludePathsTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)

    def write(self, relative, data):
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def run_tool(self, *args):
        output = io.StringIO()
        with (patch.object(rewrite, "REPO", self.root),
              patch.object(sys, "argv", ["rewrite_include_paths.py", *map(str, args)]),
              contextlib.redirect_stdout(output)):
            self.assertEqual(rewrite.main(), 0)
        return output.getvalue()

    def test_rewrite_preserves_unrelated_bytes_and_mixed_newlines(self):
        mapping = self.write("mapping.txt", b"old.h -> new.h\n")
        original = ('// 中文\r\n#include "old.h"\r\n'
                    '#include <old.h>\nint value = 1;').encode("utf-8")
        source = self.write("lib/test.cpp", original)
        self.assertIn("would rewrite 2 include(s)", self.run_tool(mapping, "--check"))
        self.assertEqual(source.read_bytes(), original)
        self.assertIn("rewrote 2 include(s)", self.run_tool(mapping))
        self.assertEqual(source.read_bytes(), original.replace(b"old.h", b"new.h"))
        self.assertIn("no include paths matched", self.run_tool(mapping))

    def test_source_selection_keeps_prefix_and_suffix_rules(self):
        yes = [self.write("lib/test.cpp", b""), self.write("tools/dir/ok.hpp", b"")]
        for relative in ("lib/build/cache.cpp", "lib/sub/third_party/cache.h",
                         "tools/corpus-input/ignored.c", "lib/.git/ignored.c",
                         "plugins/build_fixture.cpp", "lib/not-source.txt",
                         "other/source.cpp"):
            self.write(relative, b"")
        (self.root / "plugins/directory.cpp").mkdir()
        with patch.object(rewrite, "REPO", self.root):
            self.assertEqual(set(rewrite.iter_sources()), set(yes))

    def test_dry_run_and_apply_ignore_non_utf8_files(self):
        mapping = self.write("mapping.txt", b"old.h -> new.h\n")
        original = b'#include "old.h"\r\n\xff'
        source = self.write("include/example.h", original)
        self.assertIn("no include paths matched", self.run_tool(mapping, "--check"))
        self.assertIn("no include paths matched", self.run_tool(mapping))
        self.assertEqual(source.read_bytes(), original)

    def test_rewrite_does_not_follow_source_symlinks(self):
        mapping = self.write("mapping.txt", b"old.h -> new.h\n")
        original = b'#include "old.h"\n'
        with tempfile.TemporaryDirectory() as external_dir:
            external = Path(external_dir)
            outside = external / "outside.cpp"
            outside.write_bytes(original)
            normal = self.write("lib/normal.cpp", original)
            try:
                (self.root / "lib/linked.cpp").symlink_to(outside)
                (self.root / "lib/linked-dir").symlink_to(external, target_is_directory=True)
                (self.root / "tools").symlink_to(external, target_is_directory=True)
            except (OSError, NotImplementedError) as error:
                self.skipTest(f"symlinks unavailable: {error}")
            self.assertIn("would rewrite 1 include(s)", self.run_tool(mapping, "--check"))
            self.assertEqual(outside.read_bytes(), original)
            self.assertIn("rewrote 1 include(s)", self.run_tool(mapping))
            self.assertEqual(outside.read_bytes(), original)
            self.assertEqual(normal.read_bytes(), b'#include "new.h"\n')
            self.assertTrue((self.root / "lib/linked.cpp").is_symlink())


if __name__ == "__main__":
    unittest.main()
