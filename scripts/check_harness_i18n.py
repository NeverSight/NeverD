#!/usr/bin/env python3
"""Validate the NeverD Harness catalogs: the desktop Harness and its CLI
(tools/neverd-harness/i18n), terminal (tools/neverd-harness-tui/i18n)
and the workbench conversation plugin
(plugins/neverd-harness-ui/i18n). Each ships the workbench's locales with
complete coverage, matching placeholders and line breaks, and an English
catalog equal to its sources."""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

from check_docs_i18n import LOCALES
from check_gui_i18n import messages, validate_entries

REPOSITORY = Path(__file__).resolve().parents[1]
AGENT = REPOSITORY / "tools" / "neverd-harness"
HARNESS_GUI = REPOSITORY / "tools" / "neverd-harness-gui"
HARNESS_TUI = REPOSITORY / "tools" / "neverd-harness-tui"
PLUGIN = REPOSITORY / "plugins" / "neverd-harness-ui"


def translation_sources(*roots):
    """The clients' and CLI runtime's translatable QML and C++."""
    # Include gateway and new runtime directories without maintaining a second
    # list of targets. Node client probes are not Qt JavaScript.
    return [str(path) for root in roots
            for path in sorted(root.rglob("*"))
            if "tests" not in path.relative_to(root).parts
            and (path.suffix in {".cpp", ".h", ".mm", ".qml"}
                 or (path.suffix == ".js" and path.parent.name == "ui"))]


def plugin_sources():
    """The plugin's sources and the Harness client code it compiles."""
    return [*(str(path) for path in sorted(PLUGIN.glob("*.cpp"))),
            str(HARNESS_GUI / "app" / "MarkdownDocument.cpp"),
            str(AGENT / "client" / "HarnessProcess.cpp"),
            str(AGENT / "platform" / "AppPaths.cpp")]


CATALOGS = (
    ("Harness", AGENT / "i18n", "neverd-harness", lambda: translation_sources(AGENT, HARNESS_GUI)),
    ("Harness terminal", HARNESS_TUI / "i18n", "neverd-harness-tui",
     lambda: translation_sources(HARNESS_TUI)),
    ("Harness plugin", PLUGIN / "i18n", "neverd-harness-ui", plugin_sources),
)


def check(name, directory, stem, sources, lupdate, errors):
    locales = ("en", *(locale.replace("-", "_") for locale in LOCALES))
    expected = {f"{stem}_{locale}.ts" for locale in locales}
    actual = {path.name for path in directory.glob("*.ts")}
    if expected != actual:
        errors.append(f"{name}: locale files missing {sorted(expected - actual)}, "
                      f"extra {sorted(actual - expected)}")
    try:
        reference_root, reference = messages(directory / f"{stem}_en.ts")
    except (OSError, ET.ParseError, ValueError) as error:
        errors.append(f"{name}: {error}")
        return 0
    if not reference:
        errors.append(f"{name}: English source catalog is empty")
    for locale in locales:
        path = directory / f"{stem}_{locale}.ts"
        if not path.exists():
            continue
        try:
            root, entries = (reference_root, reference) if locale == "en" else messages(path)
        except (OSError, ET.ParseError, ValueError) as error:
            errors.append(str(error))
            continue
        if root.get("language") != locale:
            errors.append(f"{path.name}: expected language={locale}")
        if set(entries) != set(reference):
            errors.append(f"{path.name}: missing {sorted(set(reference) - set(entries))!r}; "
                          f"extra {sorted(set(entries) - set(reference))!r}")
        validate_entries(path, entries, locale, errors, english_plurals=False)
    if lupdate:
        with tempfile.TemporaryDirectory(prefix="neverd-harness-i18n-") as temporary:
            catalog = Path(temporary) / "sources.ts"
            # guiText() reuses an existing desktop message at runtime. Ask Qt
            # to extract its actual context and source, including split strings.
            aliases = ["-tr-function-alias", "translate+=guiText"] if directory == HARNESS_TUI / "i18n" else []
            result = subprocess.run([lupdate, *sources(), *aliases, "-no-obsolete", "-source-language", "en",
                                     "-ts", str(catalog)], capture_output=True, text=True, timeout=120)
            if result.returncode:
                errors.append(f"{name}: lupdate failed: {result.stderr}")
            else:
                try:
                    _, extracted = messages(catalog)
                    found = set(extracted)
                    if aliases:
                        _, desktop = messages(AGENT / "i18n/neverd-harness_en.ts")
                        found -= set(desktop) - set(reference)
                except (OSError, ET.ParseError, ValueError) as error:
                    errors.append(f"{name}: {error}")
                    return len(reference)
                if found != set(reference):
                    errors.append(f"{name}: English catalog is stale: missing "
                                  f"{sorted(found - set(reference))!r}; obsolete "
                                  f"{sorted(set(reference) - found)!r}")
    return len(reference)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check-sources", action="store_true",
                        help="Use lupdate to check the catalogs against the sources")
    parser.add_argument("--lupdate", help="Explicit lupdate executable; implies --check-sources")
    args = parser.parse_args()
    lupdate = None
    errors = []
    if args.check_sources or args.lupdate:
        lupdate = args.lupdate or shutil.which("lupdate") or shutil.which("lupdate6")
        if not lupdate:
            errors.append("Source validation requires lupdate; supply --lupdate PATH")
    counts = [check(*catalog, lupdate, errors) for catalog in CATALOGS]
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    print("Harness translations: " + ", ".join(
        f"{name} {count} source keys" for (name, *_), count in zip(CATALOGS, counts)) +
        f"; {len(LOCALES) + 1} locales with complete coverage and matching placeholders.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
