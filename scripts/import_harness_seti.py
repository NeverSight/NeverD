#!/usr/bin/env python3
"""Rebuild Harness file icons from a local microsoft/vscode checkout.

Run with the revision below and fonttools==4.55.7. No network, build-time
Python dependency, external font installation or VS Code process is needed.
See THIRD_PARTY_NOTICES.md and tools/neverd-harness-gui/resources/Seti-LICENSE.txt.
"""

import argparse
import hashlib
import json
from pathlib import Path

from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen
from fontTools.ttLib import TTFont

REVISION = "fd90a6deb021003d28f232fd2199a70348aa3d28"
THEME_SHA256 = "2088843e6f00a81870ed2890132fb658cf33406177a5dd58c9c7001e5184ca2a"
FONT_SHA256 = "b127762058f89b37b08d76185e3b0558f5c28859e39a3840a27cb28b9739d6e2"
OUTPUT = Path(__file__).resolve().parents[1] / "tools/neverd-harness-gui/ui/Seti.js"
# Only built-in manifests with filename associations for Seti language IDs.
PACKAGES = """
bat clojure coffeescript configuration-editing copilot cpp csharp css dart docker
dotenv extension-editing fsharp git-base go groovy handlebars html ini java
javascript json julia latex less lua make markdown-basics npm objective-c perl
php powershell prompt-basics pug python r razor ruby rust scss search-result
shellscript sql swift typescript-basics xml yaml
""".split()


def outline(glyphs, name):
    # Seti uses a 150% em in VS Code. Center the visible ink rather than the
    # font advance (some advances are wider than an em). Fit wide logos too.
    glyph = glyphs[name]
    bounds = BoundsPen(glyphs)
    glyph.draw(bounds)
    left, bottom, right, top = bounds.bounds
    scale = min(24 / 1000, 15 / max(right - left, top - bottom))
    x = 8 - scale * (left + right) / 2
    y = 8 + scale * (bottom + top) / 2
    pen = SVGPathPen(glyphs, ntos=lambda n: f"{n:.2f}".rstrip("0").rstrip("."))
    glyph.draw(TransformPen(pen, (scale, 0, 0, -scale, x, y)))
    return pen.getCommands()


# Keep Seti's families, not literal colors tied to a particular background.
# Theme.qml supplies one workbench palette for both sides of every selection.
FAMILIES = {
    "#519aba": "blue", "#8dc149": "green", "#a074c4": "violet",
    "#cbcb41": "sand", "#e37933": "copper", "#cc3e44": "rose",
    "#f55385": "rose", "#41535b": "muted", "#4d5a5e": "muted",
    "#6d8086": "muted", "#d4d7d6": "muted", None: "muted",
}
# Separate common neighbours (C/C++/C#, Java/Kotlin, JS/TS/JSX) without
# tinting filenames, Git badges, folder arrows or selection faces.
FILE_FAMILIES = {
    "_python": "jade", "_notebook": "jade", "_markdown": "violet",
    "_info": "violet", "_c": "cyan", "_go2": "cyan", "_react": "cyan",
    "_git": "copper", "_rust": "copper", "_java": "copper",
    "_c-sharp": "violet", "_kotlin": "violet", "_swift": "rose",
    "_db": "cyan", "_dart": "cyan", "_vue": "jade",
}


def associations(extensions, theme):
    # The theme uses language IDs, not extensions, for Python, C++, etc.
    # Read only declarative associations. Never load or invoke an extension.
    languages = dict(theme["languageIds"])
    names, suffixes = {}, {}
    for package in PACKAGES:
        manifest = json.loads((extensions / package / "package.json").read_bytes())
        for item in manifest["contributes"]["languages"]:
            icon = languages.get(item["id"])
            if not icon:
                continue
            for name in item.get("filenames", []):
                names[name.lower()] = icon
            for ext in item.get("extensions", []):
                if ext.startswith("."):
                    suffixes[ext[1:].lower()] = icon
                else:
                    names[ext.lower()] = icon

    # Additional spellings recognized by the Harness reader.
    for ext, language in {
        "ini": "properties", "pyx": "python", "luau": "lua", "ddl": "sql",
        "json5": "jsonc", "xsl": "xml", "xslt": "xml", "qrc": "xml",
        "ui": "xml", "plist": "xml", "nasm": "asm", "inc": "asm",
    }.items():
        suffixes.setdefault(ext, languages.get(language) or theme["fileExtensions"][language])
    names.update(theme["fileNames"])
    suffixes.update(theme["fileExtensions"])
    # VS Code has no Seti path for QML or patches. Reuse our bundled
    # Codicons; don't copy outlines from an unrelated extension.
    suffixes.update(cmake=names["cmakelists.txt"], qml="_qml", diff="_patch", patch="_patch")
    # Use the same artwork when only the reader's language ID is known.
    for language, extension in {
        "asm": "asm", "cmake": "cmake", "diff": "diff", "ini": "ini",
        "kotlin": "kt", "make": "mk", "objc": "m", "qml": "qml",
        "sh": "sh", "toml": "toml",
    }.items():
        languages.setdefault(language, suffixes[extension])
    # Keep untrusted basenames out of Object.prototype, including "constructor".
    for table, values in (("names", names), ("suffixes", suffixes), ("languages", languages)):
        data = {"." + key: value for key, value in values.items()}
        yield f"const {table} = " + json.dumps(data, sort_keys=True, indent=4)


def generate(extensions):
    path = extensions / "theme-seti/icons"
    theme_file = path / "vs-seti-icon-theme.json"
    font_file = path / "seti.woff"
    for source, expected in ((theme_file, THEME_SHA256), (font_file, FONT_SHA256)):
        if hashlib.sha256(source.read_bytes()).hexdigest() != expected:
            raise ValueError(f"Expected unmodified {source.name} from microsoft/vscode {REVISION}")
    theme = json.loads(theme_file.read_bytes())
    definitions = theme["iconDefinitions"]
    result = [
        ".pragma library",
        '.import "Codicons.js" as Codicons',
        "",
        "// Generated by scripts/import_harness_seti.py. Do not edit by hand.",
        f"// microsoft/vscode {REVISION} · extensions/theme-seti",
        "// © Jesse Weed and Microsoft Corporation (MIT), see ../resources/Seti-LICENSE.txt.",
        "// Centered 16-unit SVG outlines, shared by all colors of the same glyph.",
    ]
    with TTFont(font_file) as font:
        glyphs = font.getGlyphSet()
        cmap = font.getBestCmap()
        for char in sorted({int(d["fontCharacter"][1:], 16) for d in definitions.values()}):
            result.append(f'const g{char:x} = "{outline(glyphs, cmap[char])}"')

    result.extend(["", "// [outline, workbench color family]", "const icons = {"])
    for key, item in sorted(definitions.items()):
        if key.endswith("_light"):
            continue
        char = int(item["fontCharacter"][1:], 16)
        family = FILE_FAMILIES.get(key, FAMILIES[item.get("fontColor")])
        result.append(f'    "{key}": [g{char:x}, "{family}"],')
    result.extend([
        '    "_qml": [Codicons.paths.desktop, "green"],',
        '    "_patch": [Codicons.paths.diff_single, "jade"],',
        "}", "", f'const fallback = "{theme["file"]}"', "",
    ])
    result.extend(associations(extensions, theme))
    return "\n".join(result) + "\n"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("vscode", type=Path)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    data = generate(args.vscode / "extensions").encode()
    if args.check:
        if data != OUTPUT.read_bytes():
            raise SystemExit(f"Stale {OUTPUT}")
    else:
        OUTPUT.write_bytes(data)
