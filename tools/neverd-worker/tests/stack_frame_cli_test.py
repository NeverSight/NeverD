#!/usr/bin/env python3
"""CLI/worker stack policy parity, refusal, and executable C semantics."""

import argparse
import copy
import json
from pathlib import Path
import re
import subprocess
import tempfile

from source_synthesis_test import ENTRY, elf
from source_variable_edits_test import fixture
from source_variable_types_test import ok, source
from transport_test import Client
from call_site_types_test import pe
from stack_frame_test import indexed_fixture


def check_layout(invoke, root, compiler):
    # A full text view uses the same checked projection as F5. C on
    # stdout is also a translation unit; JSON stays in the engine's
    # original row/byte coordinates. Neither is a stack policy.
    entry, caller, fill = indexed_fixture()
    indexed = root / "indexed.exe"
    indexed.write_bytes(pe(caller + fill))
    for flags in ([], ["--llvm"]):
        args = ["--func", hex(entry), *flags]
        compact = invoke(*args, path=indexed).stdout
        assert "uint16_t var_m68;" in compact and "uint16_t var_m58[44];" in compact, compact
        assert "var_m58[1]" in compact and "_Alignas(" not in compact, compact
        assert not any(x in compact for x in ("stack_storage", "frame0.", "gap2[", "=== NeverD"))
        original = invoke(*args, "--stack-layout", path=indexed).stdout
        assert "_Alignas(16) struct" in original and "gap2[14]" in original
        assert invoke(*args, "--exact", path=indexed).stdout == original
        pages = json.loads(invoke(*args, "--json", path=indexed).stdout)["pages"]
        assert original == "".join(page["text"] for page in pages)
        assert pages[0]["frame_suffix"]["alignment"] == 2
        for options, expected in (([], compact), (["--stack-layout"], original)):
            assert invoke(*args, *options, "-o", "-", path=indexed).stdout == expected
            target = root / "display.c"
            invoke(*args, *options, "-o", str(target), path=indexed)
            assert target.read_text(encoding="utf-8") == expected
            if Path(compiler).stem.lower() not in ("cl", "clang-cl"):
                subprocess.run([compiler, "-std=c17", "-fno-strict-aliasing",
                                "-c", str(target), "-o", str(root / "display.o")],
                               cwd=root, check=True, timeout=60)
        # Whole-program spelling cannot assume one function's split
        # evidence. The pointer must stay inside the backing object.
        unit = invoke(*flags, path=indexed).stdout
        assert "var_m68[52]" in unit and "&var_m68[8]" in unit, unit
        assert "_Alignas(16) struct" in invoke(
            *flags, "--stack-layout", path=indexed).stdout
    # An observation before the proposed split invalidates separation.
    indexed.write_bytes(pe(caller + bytes.fromhex("668951f0") + fill))
    for flags in ([], ["--llvm"]):
        compact = invoke("--func", hex(entry), *flags, path=indexed).stdout
        assert "var_m68[52]" in compact and "var_m58[44]" not in compact, compact
    for flags in (["--json"], ["--stack-frame-info"], ["--language=cpp"],
                  ["--check-all"], ["--devirtualize"]):
        invoke("--func", hex(entry), "--stack-layout", *flags,
               path=indexed, success=False)

    # Win64: pass the base of a 40-byte object to a leaf that stores
    # two 32-bit words (offsets 0 and 28). Length is not element count.
    header = bytes.fromhex("4883ec48 89ca 488d4c2420 e810000000 4883c448 c3")
    header = header.ljust(32, b"\xcc")
    fixed = root / "fixed.exe"
    fixed.write_bytes(pe(header + bytes.fromhex(
        "4883ec28 8911 89511c 89d0 4883c428 c3")))
    for flags in ([], ["--llvm"]):
        args = ["--func", hex(entry), *flags]
        compact = invoke(*args, path=fixed).stdout
        page = json.loads(invoke(*args, "--json", path=fixed).stdout)["pages"][0]
        assert "_Alignas(16) struct" in page["text"]
        assert page["frame_alignment"] == {
            "bytes": 40, "alignment": 4, "element_bytes": 4}, page
        assert "frame_suffix" not in page
        assert "_Alignas(" not in compact, compact
        if flags:
            assert "uint8_t var_m20[32];" in compact and "&frame.var_m28" in compact
        else:
            assert "uint32_t var_m28[10];" in compact, compact
        if Path(compiler).stem.lower() in ("cl", "clang-cl"):
            continue
        # Link a separate synthetic borrower to avoid assuming the form
        # of the open prototype. Check the lowest and last written word.
        caller = root / "caller.c"
        callee = root / "callee.c"
        program = root / "words.exe"
        caller.write_text(compact + """
int main(void) { return sub_140001000(91) != 91; }
""", encoding="utf-8")
        signature = ("uint64_t sub_140001020(uint64_t p, uint32_t n)" if flags
                     else "int64_t sub_140001020(uintptr_t p, int32_t n)")
        callee.write_text("#include <stdint.h>\n" + signature + """
{
    if (p % _Alignof(uint32_t)) return 0;
    volatile uint32_t *a = (volatile uint32_t *)(uintptr_t)p;
    a[0] = n;
    a[7] = n + 1;
    return a[7] == a[0] + 1 ? a[0] : 0;
}
""", encoding="utf-8")
        subprocess.run([compiler, "-std=c17", "-O2", "-fno-strict-aliasing",
                        str(caller), str(callee), "-o", str(program)],
                       cwd=root, check=True, timeout=60)
        subprocess.run([str(program)], cwd=root, check=True, timeout=10)
    # Returning the pointer makes its alignment observable.
    fixed.write_bytes(pe(header + bytes.fromhex(
        "4883ec28 8911 89511c 4889c8 4883c428 c3")))
    for flags in ([], ["--llvm"]):
        text = invoke("--func", hex(entry), *flags, path=fixed).stdout
        assert "_Alignas(16)" in text, text


def run(worker, cli, compiler):
    with tempfile.TemporaryDirectory(prefix="neverd-stack-cli-") as directory:
        root = Path(directory)
        binary = root / "frame.elf"
        binary.write_bytes(fixture())
        policy_file = root / "frame.json"

        def invoke(*arguments, path=binary, success=True):
            result = subprocess.run(
                [cli, "decompile", str(path), *arguments],
                capture_output=True, text=True, timeout=60)
            assert (result.returncode == 0) == success, (
                arguments, result.returncode, result.stdout, result.stderr)
            return result

        def inspect(path=binary, *arguments):
            return json.loads(invoke(
                "--func", hex(ENTRY), "--stack-frame-info", "--json",
                *arguments, path=path).stdout)

        def write_policy(policy):
            policy_file.write_text(json.dumps(policy), encoding="utf-8")

        check_layout(invoke, root, compiler)

        inspected = inspect()
        policy = inspected["policy"]
        assert policy["snapshot"] == inspected["snapshot"]
        assert len(policy["input_sha256"]) == 64
        assert any(a["offset"] == -16 and a["bytes"] == 8
                   for a in inspected["accesses"]), inspected
        # A complete inspection result and a bare policy are both accepted.
        invoke("--func", hex(ENTRY), "--stack-frame-info", "--json",
               "-o", str(policy_file))
        assert json.loads(policy_file.read_text()) == inspected
        assert inspect(binary, "--stack-frame", str(policy_file)) == inspected
        policy["variables"] = [
            {"offset": -16, "bytes": 8, "name": "saved_context",
             "type": "uint64_t"}]
        policy["points"] = [{"address": hex(ENTRY), "after": -40}]
        write_policy(policy)
        with Client(worker) as client:
            ok(client, "open", {"path": str(binary), "analysis": False})
            worker_info = ok(client, "stack_frame", {"address": hex(ENTRY)})
            assert worker_info["snapshot"] == inspected["snapshot"]
            def normalized_accesses(info):
                return [{**a, "address": int(a["address"], 16)}
                        for a in info["accesses"]]
            assert normalized_accesses(worker_info) == normalized_accesses(inspected)
            native = {rep: source(client, rep)["text"]
                      for rep in ("low", "med", "llvm")}
            ok(client, "code_edit", {
                "address": hex(ENTRY), "representation": "c",
                "kind": "stack_frame", "stack_frame": policy})
            for route in ("c", "llvmc"):
                flags = ["--llvm"] if route == "llvmc" else []
                output = json.loads(invoke(
                    "--func", hex(ENTRY), "--stack-frame", str(policy_file),
                    "--json", *flags).stdout)
                text = "".join(page["text"] for page in output["pages"])
                # The workbench gives the symbol-less ELF entry its display
                # name, while the CLI keeps the engine's address-based name.
                worker_text = re.sub(r"\bstart\b", "sub_400078",
                                     source(client, route)["text"])
                assert text == worker_text, route
                variables = output["pages"][0]["source_variables"]
                assert any(v["name"] == "saved_context" and
                           v.get("stack_offset") == -16 for v in variables)
                result_type = re.search(r"(u?int64_t) sub_500000\(", text).group(1)
                harness = (
                    f"\nstatic int calls; {result_type} sub_500000() "
                    "{ return ++calls; }\n"
                    "int main(void) { return sub_400078(17) != 2 || calls != 3; }\n")
                c_file, program = root / f"{route}.c", root / f"{route}.exe"
                c_file.write_text(text + harness, encoding="utf-8")
                if Path(compiler).stem.lower() in ("cl", "clang-cl"):
                    command = [compiler, "/nologo", "/TC", "/std:c11",
                               str(c_file), "/Fe:" + str(program)]
                else:
                    command = [compiler, "-std=c11", "-fno-strict-aliasing",
                               str(c_file), "-o", str(program)]
                built = subprocess.run(command, cwd=root, capture_output=True,
                                       text=True, timeout=60)
                assert built.returncode == 0, built.stdout + built.stderr
                subprocess.run([str(program)], cwd=root, check=True, timeout=10)
            for route, text in native.items():
                assert source(client, route)["text"] == text
        # Source optimization options must not be forwarded to the other
        # representation during the cross-route storage check.
        invoke("--func", hex(ENTRY), "--stack-frame", str(policy_file),
               "--llvm", "--llvm-opt=O1", "--json")

        # Query, invalid options and failed policies never truncate an output.
        output_file = root / "keep.c"
        output_file.write_text("keep", encoding="utf-8")
        for field, value in (("snapshot", "obsolete"),
                             ("input_sha256", "0" * 64),
                             ("points", [{"address": hex(ENTRY + 1), "after": -40}]),
                             ("points", [{"address": hex(ENTRY), "after": 1 << 30}]),
                             ("variables", [{"offset": -16, "bytes": 4, "name": "x"}]),
                             ("variables", [{"offset": -16, "bytes": 8, "name": "int"}]),
                             ("variables", [{"offset": -16, "bytes": 8, "name": "x", "type": 42}]),
                             ("corrections", [])):
            bad = copy.deepcopy(policy)
            bad[field] = value
            write_policy(bad)
            invoke("--func", hex(ENTRY), "--stack-frame", str(policy_file),
                   "-o", str(output_file), success=False)
            assert output_file.read_text() == "keep"
        write_policy(policy)
        for flags in ([], ["--func", hex(ENTRY), "--no-opt"],
                      ["--func", hex(ENTRY), "--devirtualize"],
                      ["--func", hex(ENTRY), "--language=rust"]):
            invoke(*flags, "--stack-frame", str(policy_file), success=False)
        for malformed in ("[]", "{", '{"policy":[]}', " " * (128 * 1024 + 1)):
            policy_file.write_text(malformed, encoding="utf-8")
            invoke("--func", hex(ENTRY), "--stack-frame", str(policy_file),
                   success=False)

        dynamic = root / "dynamic.elf"
        data = bytearray(fixture())
        data[120:124] = bytes.fromhex("4883e4f0")  # and rsp, -16
        dynamic.write_bytes(data)
        unknown = inspect(dynamic)
        assert next(i for i in unknown["instructions"]
                    if int(i["address"], 16) == ENTRY)["after"] is None
        correction = unknown["policy"]
        correction["points"] = [{"address": hex(ENTRY), "after": -40}]
        write_policy(correction)
        repaired = inspect(dynamic, "--stack-frame", str(policy_file))
        assert next(i for i in repaired["instructions"]
                    if int(i["address"], 16) == ENTRY)["after"] == -40
        assert any(a["offset"] == -16 for a in repaired["accesses"])

        # An observed slot optimized out of HighC must not silently lose its
        # requested name when accessed directly through the C API/CLI.
        folded = root / "folded.elf"
        folded.write_bytes(elf(bytes.fromhex(
            "4883ec10 48c7042407000000 488b0424 4883c410 c3")))
        folded_policy = inspect(folded)["policy"]
        folded_policy["variables"] = [
            {"offset": -16, "bytes": 8, "name": "must_survive"}]
        write_policy(folded_policy)
        refused = invoke("--func", hex(ENTRY), "--stack-frame", str(policy_file),
                         path=folded, success=False)
        assert "independent named storage" in refused.stderr, refused.stderr
        # Explicit empty policy returns the ordinary automatic source.
        write_policy({})
        baseline = invoke("--func", hex(ENTRY), "--json", path=folded).stdout
        reset = invoke("--func", hex(ENTRY), "--json", "--stack-frame",
                       str(policy_file), path=folded).stdout
        assert json.loads(baseline) == json.loads(reset)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("worker")
    parser.add_argument("cli")
    parser.add_argument("--cc", required=True)
    args = parser.parse_args()
    run(args.worker, args.cli, args.cc)
