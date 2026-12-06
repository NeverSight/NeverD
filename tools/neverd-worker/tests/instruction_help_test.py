#!/usr/bin/env python3
"""Compare the worker's instruction reference with the engine's C API and CLI."""

import argparse
import ctypes
import json
from pathlib import Path
import subprocess
import tempfile

from transport_test import Client

QUERIES = (
    ("x86_64", "jz", "zh-CN"),
    ("x86_64", "rep movsb", "ja"),
    ("aarch64", "b.eq", "de"),
    ("evm", "push20", "ar"),
    ("sbf", "add64", "ru"),
)


def run(args):
    library = ctypes.CDLL(str(Path(args.library).resolve()))
    library.neverd_session_create.restype = ctypes.c_void_p
    library.neverd_session_destroy.argtypes = [ctypes.c_void_p]
    library.neverd_instruction_help_json.restype = ctypes.c_void_p
    library.neverd_instruction_help_json.argtypes = [
        ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p]
    library.neverd_free_string.argtypes = [ctypes.c_void_p]
    session = library.neverd_session_create()
    assert session

    def engine_reply(architecture, mnemonic, language):
        owned = library.neverd_instruction_help_json(
            session, architecture.encode(), mnemonic.encode(), language.encode())
        assert owned, (architecture, mnemonic)
        try:
            return json.loads(ctypes.string_at(owned).decode("utf-8"))
        finally:
            library.neverd_free_string(owned)

    try:
        with Client(args.worker) as client:
            assert "instruction_help" in client.hello["capabilities"]

            # No binary is open: naming the architecture is enough.
            for architecture, mnemonic, language in QUERIES:
                answer = client.call("instruction_help", {
                    "architecture": architecture, "mnemonic": mnemonic, "language": language})
                assert answer["status"] == "ok", answer
                assert answer["payload"] == engine_reply(architecture, mnemonic, language), answer
                assert answer["payload"]["found"] is True
                assert answer["project_id"] == "" and answer["revision"] == "0", answer
            if args.cli:
                for architecture, mnemonic, language in QUERIES:
                    printed = subprocess.run(
                        [args.cli, "isa", f"--arch={architecture}", f"--lang={language}",
                         "--json", mnemonic],
                        check=True, capture_output=True, text=True, encoding="utf-8")
                    assert json.loads(printed.stdout) == engine_reply(architecture, mnemonic, language)

            # A mnemonic the reference lacks is an answer, not an error.
            missing = client.call("instruction_help", {
                "architecture": "x86_64", "mnemonic": "nosuchinstruction", "language": "fr"})
            assert missing["status"] == "ok", missing
            assert missing["payload"]["found"] is False
            assert missing["payload"]["reason"] == "no_entry"
            assert missing["payload"]["message"]

            # Refusals are loud, and leave the project untouched.
            for payload in ({}, {"mnemonic": ""}, {"architecture": "x86_64"}):
                refused = client.call("instruction_help", payload)
                assert refused["error"]["code"] == "invalid_request", refused
                assert refused["revision"] == "0"
            nowhere = client.call("instruction_help", {"mnemonic": "mov"})
            assert nowhere["status"] != "ok", nowhere
            assert nowhere["error"]["code"] == "engine_error", nowhere

            # With a binary open, the architecture defaults to the binary's, and
            # asking changes neither its revision nor its file.
            with tempfile.TemporaryDirectory(prefix="neverd-isa-help-") as directory:
                binary = Path(directory) / "inspection.evm"
                contents = "0x600160020100"
                binary.write_text(contents, encoding="ascii")
                opened = client.call("open", {"path": str(binary),
                                              "read_only": True, "analysis": False})
                assert opened["status"] == "ok", opened
                before = client.call("metadata")
                implied = client.call("instruction_help", {"mnemonic": "add", "language": "ko"})
                after = client.call("metadata")
                assert implied["status"] == "ok", implied
                assert implied["payload"]["family"] == "evm", implied
                assert implied["payload"] == engine_reply("evm", "add", "ko")
                assert implied["revision"] == before["revision"] == after["revision"]
                assert before["payload"] == after["payload"]
                assert binary.read_text(encoding="ascii") == contents

            if args.legacy_worker:
                with Client(args.legacy_worker) as legacy:
                    assert "instruction_help" not in legacy.hello["capabilities"]
                    unavailable = legacy.call("instruction_help", {
                        "architecture": "x86_64", "mnemonic": "mov"})
                    assert unavailable["error"]["code"] == "unsupported", unavailable
    finally:
        library.neverd_session_destroy(session)
    print("instruction reference: worker/C parity, optional CLI parity, "
          "implied architecture and legacy refusal passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker")
    parser.add_argument("library")
    parser.add_argument("--cli")
    parser.add_argument("--legacy-worker")
    run(parser.parse_args())
