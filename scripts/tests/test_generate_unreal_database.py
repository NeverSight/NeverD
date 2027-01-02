import json
import tempfile
import unittest
from pathlib import Path

from scripts.generate_unreal_database import generate


def write(root, name, data):
    (root / name).write_text(json.dumps(data), encoding="utf-8")


def database(root, symbols=True):
    write(root, "serialization.json", {
        "format_version": 1,
        "series": {"5.9": {"test": 1018}},
    })
    write(root, "fingerprints.json", {
        "format_version": 1,
        "files": [{
            "size": 1,
            "sha256": "0" * 64,
            "git_blob": "0" * 40,
            "kind": "asset",
        }],
        "controls": [],
    })
    if symbols:
        write(root, "symbols.json", {
            "format_version": 1,
            "functions": [{
                "id": "uobject_process_event",
                "feature": "event_dispatch",
                "name": "ProcessEvent",
                "qualified_name": "UObject::ProcessEvent",
                "class": "UObject",
                "declaration": "virtual void ProcessEvent(UFunction* Function, void* Parms)",
                "msvc_export_prefix": "?ProcessEvent@UObject@@",
                "itanium_prefix": "_ZN7UObject12ProcessEvent",
            }],
            "globals": [{
                "id": "gengine",
                "feature": "engine_global",
                "name": "GEngine",
                "qualified_name": "GEngine",
                "type": "UEngine*",
                "kind": "exported_global_variable",
                "msvc_symbol": "?GEngine@@3PEAVUEngine@@EA",
                "itanium_symbol": "GEngine",
                "macho_symbol": "_GEngine",
            }],
        })


class GenerateUnrealDatabaseTests(unittest.TestCase):
    def test_symbol_rows_are_emitted(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch)
            database(root)
            text = generate(root)
        self.assertIn('{"uobject_process_event", "event_dispatch", "ProcessEvent", '
                      '"UObject::ProcessEvent", "?ProcessEvent@UObject@@", '
                      '"_ZN7UObject12ProcessEvent"},', text)
        self.assertIn("constexpr ArrayRef<APISymbol> APISymbols(APISymbolData);", text)
        self.assertIn('{"gengine", "engine_global", "GEngine", "GEngine", '
                      '"UEngine*", "?GEngine@@3PEAVUEngine@@EA", "GEngine", '
                      '"_GEngine"},', text)
        self.assertIn("constexpr ArrayRef<GlobalSymbol> GlobalSymbols(GlobalSymbolData);", text)

    def test_missing_symbol_table_keeps_source_only_builds_usable(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch)
            database(root, symbols=False)
            text = generate(root)
        self.assertIn("constexpr ArrayRef<APISymbol> APISymbols;", text)
        self.assertIn("constexpr ArrayRef<GlobalSymbol> GlobalSymbols;", text)

    def test_symbol_text_is_rejected_when_not_one_cpp_literal(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch)
            database(root)
            data = json.loads((root / "symbols.json").read_text(encoding="utf-8"))
            data["functions"][0]["qualified_name"] = 'bad"injection'
            write(root, "symbols.json", data)
            with self.assertRaises(ValueError):
                generate(root)

    def test_global_spelling_is_validated(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch)
            database(root)
            data = json.loads((root / "symbols.json").read_text(encoding="utf-8"))
            data["globals"][0]["macho_symbol"] = "GEngine"
            write(root, "symbols.json", data)
            with self.assertRaises(ValueError):
                generate(root)


if __name__ == "__main__":
    unittest.main()
