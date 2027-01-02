"""Compile the pinned Unreal metadata into typed Object Inspector tables."""

import json
from pathlib import Path
import re
import sys


def load(root, name):
    data = json.loads((root / name).read_text(encoding="utf-8"))
    if data["format_version"] != 1:
        raise ValueError(f"unsupported Unreal database format in {name}")
    return data


def text(item, key):
    value = item[key]
    if (type(value) is not str or not value or len(value) > 512
            or any(ord(char) < 0x20 or ord(char) > 0x7e or char in '"\\'
                   for char in value)):
        raise ValueError(f"invalid Unreal symbol {key}")
    return value


def generate(root):
    series = load(root, "serialization.json")["series"]
    files = load(root, "fingerprints.json")
    symbols_path = root / "symbols.json"
    symbols = (load(root, "symbols.json") if symbols_path.exists()
               else {"functions": [], "globals": []})
    if not series or not files["files"]:
        raise ValueError("empty Unreal database")
    lines = ["// Generated from signatures/engines/unreal.",
             "constexpr VersionDefault Defaults[] = {"]
    for label, sources in series.items():
        if not re.fullmatch(r"[45]\.[0-9]+", label) or not sources:
            raise ValueError(f"invalid series {label}")
        values = set(sources.values())
        for value in sorted(values):
            if type(value) is not int or not 0 < value <= 0x7fffffff:
                raise ValueError(f"invalid serialization version for {label}")
            disputed = "true" if len(values) > 1 else "false"
            lines.append(f'  {{"{label}", {value}, {disputed}}},')
    lines += ["};", "constexpr Fingerprint Files[] = {"]
    seen = set()
    for group in ("files", "controls"):
        for item in files[group]:
            size, digest, blob = item["size"], item["sha256"], item["git_blob"]
            if (type(size) is not int or not 0 < size <= 0x7fffffffffffffff
                    or not re.fullmatch("[a-f0-9]{64}", digest) or digest in seen
                    or not re.fullmatch("[a-f0-9]{40}", blob)):
                raise ValueError(f"invalid or repeated fingerprint {digest}")
            seen.add(digest)
            kind = item["kind"]
            field = {"legacy_package": "series", "asset": None,
                     "editor_module": "file_version", "source_manifest": "version"}[kind]
            version = item[field] if field else ""
            if field and not re.fullmatch(r"UE[12]|UE3/UDK|[0-9]+(?:\.[0-9]+){2,3}", version):
                raise ValueError(f"invalid {kind} version")
            control = "true" if group == "controls" else "false"
            lines.append(f'  {{{size}ULL, "{digest}", "{blob}", "{kind}", "{version}", {control}}},')
    lines += ["};"]
    rows = []
    seen.clear()
    for item in symbols["functions"]:
        values = [text(item, key) for key in
                  ("id", "feature", "name", "qualified_name", "msvc_export_prefix",
                   "itanium_prefix")]
        owner = text(item, "class")
        declaration = text(item, "declaration").rstrip()
        declaration = re.sub(r"\s+(?:override|final)\s*$", "", declaration)
        declaration = re.sub(r"\s+noexcept(?:\s*\([^)]*\))?\s*$", "", declaration)
        const = "K" if re.search(r"\sconst$", declaration) else ""
        expected_itanium = f"_ZN{const}{len(owner)}{owner}{len(values[2])}{values[2]}"
        if (values[0] in seen or not values[4].startswith("?")
                or values[5] != expected_itanium):
            raise ValueError(f"invalid or repeated Unreal symbol {values[0]}")
        seen.add(values[0])
        rows.append('  {' + ', '.join(f'"{value}"' for value in values) + '},')
    if not rows:
        lines += ["constexpr ArrayRef<APISymbol> APISymbols;"]
    else:
        lines += ["constexpr APISymbol APISymbolData[] = {", *rows, "};",
                  "constexpr ArrayRef<APISymbol> APISymbols(APISymbolData);"]
    rows = []
    for item in symbols.get("globals", []):
        values = [text(item, key) for key in
                  ("id", "feature", "name", "qualified_name", "type",
                   "msvc_symbol", "itanium_symbol", "macho_symbol")]
        if (item.get("kind") != "exported_global_variable" or values[0] in seen
                or not values[5].startswith("?")
                or values[7] != "_" + values[6]):
            raise ValueError(f"invalid or repeated Unreal global {values[0]}")
        seen.add(values[0])
        rows.append('  {' + ', '.join(f'"{value}"' for value in values) + '},')
    if not rows:
        lines += ["constexpr ArrayRef<GlobalSymbol> GlobalSymbols;"]
    else:
        lines += ["constexpr GlobalSymbol GlobalSymbolData[] = {", *rows, "};",
                  "constexpr ArrayRef<GlobalSymbol> GlobalSymbols(GlobalSymbolData);"]
    return "\n".join(lines + [""])


if __name__ == "__main__":
    Path(sys.argv[2]).write_text(generate(Path(sys.argv[1])), encoding="utf-8")
