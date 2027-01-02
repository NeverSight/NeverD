#!/usr/bin/env python3
"""Compare the worker's IR reference with the engine's C API and CLI."""

import argparse
import ctypes
import json
from pathlib import Path
import subprocess
import tempfile

from transport_test import Client

QUERIES = (
    ("INT_ADD", "zh-CN"),
    ("ATOMIC_ADD seq_cst", "de"),
    ("NdOp::FLOAT_FMA", "zh-TW"),
    ("FLOAT_INT2FLOAT", "ko"),
    ("FLOAT_UINT2FLOAT", "es"),
    ("PHI", "ar"),
    ("cond_br", "fr"),
    ("lowir", "ja"),
    ("medir", "ko"),
    ("ordering", "ru"),
)
LISTS = ("en", "zh-TW", "es")


def run(args):
    library = ctypes.CDLL(str(Path(args.library).resolve()))
    library.neverd_session_create.restype = ctypes.c_void_p
    library.neverd_session_destroy.argtypes = [ctypes.c_void_p]
    library.neverd_ir_help_json.restype = ctypes.c_void_p
    library.neverd_ir_help_json.argtypes = [
        ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p]
    library.neverd_ir_help_list_json.restype = ctypes.c_void_p
    library.neverd_ir_help_list_json.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
    library.neverd_free_string.argtypes = [ctypes.c_void_p]
    session = library.neverd_session_create()
    assert session

    def take(owned, what):
        assert owned, what
        try:
            return json.loads(ctypes.string_at(owned).decode("utf-8"))
        finally:
            library.neverd_free_string(owned)

    def engine_reply(name, language):
        return take(library.neverd_ir_help_json(session, name.encode(), language.encode()), name)

    def engine_list(language):
        return take(library.neverd_ir_help_list_json(session, language.encode()), language)

    try:
        with Client(args.worker) as client:
            assert "ir_help" in client.hello["capabilities"]

            # No binary is open: an operation is the same for every instruction set.
            for name, language in QUERIES:
                answer = client.call("ir_help", {"name": name, "language": language})
                assert answer["status"] == "ok", answer
                assert answer["payload"] == engine_reply(name, language), answer
                assert answer["payload"]["found"] is True, answer
                assert answer["project_id"] == "" and answer["revision"] == "0", answer
            lowir = client.call("ir_help", {"name": "INT_ADD", "language": "ja"})["payload"]
            assert lowir["kind"] == "operation" and lowir["entry"]["opcode"] == "INT_ADD", lowir
            assert lowir["entry"]["levels"] == ["low", "med"], lowir
            assert [e["op"] for e in lowir["entry"]["examples"]][0].startswith("INT_ADD "), lowir
            topic = client.call("ir_help", {"name": "lowir", "language": "ja"})["payload"]
            assert topic["kind"] == "topic" and topic["entry"]["topic"] == "lowir", topic

            # Without a name the reference lists everything it documents.
            for language in LISTS:
                listed = client.call("ir_help", {"language": language})
                assert listed["status"] == "ok", listed
                assert listed["payload"] == engine_list(language), listed
                assert listed["payload"]["found"] is True
                assert listed["payload"]["count"] == len(listed["payload"]["entries"]) >= 70
                assert {t["topic"] for t in listed["payload"]["topics"]} >= {"lowir", "medir"}
            assert client.call("ir_help", {})["payload"] == engine_list("")

            if args.cli:
                for name, language in QUERIES:
                    words = name.split()
                    printed = subprocess.run(
                        [args.cli, "ir", f"--lang={language}", "--json", *words],
                        check=True, capture_output=True, text=True, encoding="utf-8")
                    assert json.loads(printed.stdout) == engine_reply(name, language)
                for language in LISTS:
                    printed = subprocess.run(
                        [args.cli, "ir", f"--lang={language}", "--list", "--json"],
                        check=True, capture_output=True, text=True, encoding="utf-8")
                    assert json.loads(printed.stdout) == engine_list(language)
                # A name the reference lacks is a failure the shell can see.
                missing = subprocess.run(
                    [args.cli, "ir", "--lang=de", "NO_SUCH_OP"], capture_output=True,
                    text=True, encoding="utf-8")
                assert missing.returncode == 1 and "NO_SUCH_OP" in missing.stderr, missing

            # A name the reference lacks is an answer, not an error.
            missing = client.call("ir_help", {"name": "NO_SUCH_OP", "language": "fr"})
            assert missing["status"] == "ok", missing
            assert missing["payload"]["found"] is False
            assert missing["payload"]["reason"] == "no_entry"
            assert missing["payload"]["message"]

            # Refusals are loud, and leave the project untouched.
            for payload in ({"name": 5}, {"language": 5}, ["INT_ADD"]):
                refused = client.call("ir_help", payload)
                assert refused["status"] != "ok", refused
                assert refused["error"]["code"] == "invalid_request", refused
                assert refused["revision"] == "0"

            # With a binary open, asking changes neither its revision nor its file.
            with tempfile.TemporaryDirectory(prefix="neverd-ir-help-") as directory:
                binary = Path(directory) / "inspection.evm"
                contents = "0x600160020100"
                binary.write_text(contents, encoding="ascii")
                opened = client.call("open", {"path": str(binary),
                                              "read_only": True, "analysis": False})
                assert opened["status"] == "ok", opened
                before = client.call("metadata")
                asked = client.call("ir_help", {"name": "INT_SUB", "language": "es"})
                after = client.call("metadata")
                assert asked["status"] == "ok", asked
                assert asked["payload"] == engine_reply("INT_SUB", "es")
                assert asked["revision"] == before["revision"] == after["revision"]
                assert before["payload"] == after["payload"]
                assert binary.read_text(encoding="ascii") == contents

            if args.legacy_worker:
                with Client(args.legacy_worker) as legacy:
                    assert "ir_help" not in legacy.hello["capabilities"]
                    unavailable = legacy.call("ir_help", {"name": "INT_ADD"})
                    assert unavailable["error"]["code"] == "unsupported", unavailable
    finally:
        library.neverd_session_destroy(session)
    print("IR reference: worker/C parity, optional CLI parity, listing, "
          "refusals and legacy refusal passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker")
    parser.add_argument("library")
    parser.add_argument("--cli")
    parser.add_argument("--legacy-worker")
    run(parser.parse_args())
