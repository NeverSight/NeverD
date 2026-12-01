#!/usr/bin/env python3
"""Check the unified scan across the CLI, Python SDK and workbench worker."""
import argparse
from collections import Counter
import ctypes
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from call_site_types_test import pe
from transport_test import Client

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "pluginsdk/python"))
from neverd_plugin.api import Session
from neverd_plugin.ffi import HostAPI


def cli_report(cli, path, *flags, trace=False):
    env = dict(os.environ, NEVERD_NATIVE_PHASES="1" if trace else "0")
    run = subprocess.run([cli, "scan", *flags, str(path)], capture_output=True,
                         text=True, timeout=90, env=env)
    report = json.loads(run.stdout)
    assert run.returncode == {"SAFE": 0, "UNKNOWN": 1, "UNSAFE": 2}[report["verdict"]], run.stderr
    if trace:
        assert run.stderr.count("phase=session_load event=begin") == 1, run.stderr
        assert run.stderr.count("stage=low_ir event=begin") == 1, run.stderr
        assert run.stderr.count("stage=machine_med_ir event=begin") == 1, run.stderr
        assert "stage=llvm_emission" not in run.stderr, run.stderr
    return report, run.stdout


def findings(rows):
    return Counter(json.dumps(row, sort_keys=True) for row in rows)


class BorrowedSession:
    def session_address(self, handle):
        return handle


def sdk_reports(host, path, catalog=None, analyzers=("both", "audit", "hunt")):
    handle = host.call("neverd_session_create")
    assert handle
    try:
        session = Session(handle, _native=BorrowedSession(), _host=host)
        session.load(path)
        return {name: session.scan(analyzer=name, sinks=str(catalog) if catalog else None)
                for name in analyzers}
    finally:
        host.call("neverd_session_destroy", handle)


def observations(report, analyzer):
    return [obs["finding"] for group in report["findings"] for obs in group["observations"]
            if obs["analyzer"] == analyzer]


def verify(cli, worker, host, path, expected):
    reports = sdk_reports(host, path)
    combined, serialized = cli_report(cli, path, trace=True)
    assert combined["schema"] == "neverd.memory-safety-scan" and combined["schema_version"] == 1
    assert combined["verdict"] == expected, combined
    assert combined == reports["both"]
    assert cli_report(cli, path)[1] == serialized
    for name, other in (("audit", "hunt"), ("hunt", "audit")):
        single, _ = cli_report(cli, path, "--analyzer=" + name, trace=True)
        assert single == reports[name]
        assert single["analyzers"][other]["state"] == "disabled"
        assert not observations(single, other)
        assert findings(observations(single, name)) == findings(observations(combined, name))
        assert single["analyzers"][name] == combined["analyzers"][name]
    if expected == "SAFE":
        assert combined["coverage_complete"] and not combined["findings"]
    elif expected == "UNKNOWN":
        assert not combined["coverage_complete"] and not combined["findings"]
        assert all(row["state"] == "unsupported" and row["error"]
                   for row in combined["analyzers"].values())
    else:
        for name in ("audit", "hunt"):
            assert any(row["verdict"] == "UNSAFE" for row in observations(combined, name))
        limited, _ = cli_report(cli, path, "--max-call-depth=1",
                                "--max-summary-iterations=1")
        assert not limited["coverage_complete"]
        assert any(row["state"] == "budget_exhausted" for row in limited["analyzers"].values())
    if worker:
        with Client(worker) as client:
            assert "memory_safety_scan" in client.hello["capabilities"]
            opened = client.call("open", {"path": str(path), "analysis": False, "warm": False}, timeout=90)
            assert opened["status"] == "ok", opened
            for name, report in reports.items():
                payload = {} if name == "both" else {"analyzer": name}
                response = client.call("memory_safety_scan", payload, timeout=90)
                assert response["status"] == "ok", response
                assert response["payload"] == report, (name, response["payload"], report)
            assert client.call("memory_safety_scan", {"analyzer": "typo"})["error"]["code"] == "invalid_request"


def verify_direct_read_initialization(cli, worker, host, root):
    # All three read the caller's scalar field through RCX on Win64.
    cases = (
        ("borrowed", "8b 01 c3", 0, 1),                    # load 4
        ("initialized", "c7 01 07 00 00 00 0f b6 01 c3", 1, 0),  # store 4, load 1
        ("partial", "c6 01 07 8b 01 c3", 0, 1),            # store 1, load 4
    )
    for name, code, written, unresolved in cases:
        path = root / (name + ".exe")
        path.write_bytes(pe(bytes.fromhex(code)))
        report, _ = cli_report(cli, path, "--analyzer=audit")
        assert report["verdict"] == "SAFE" and report["coverage_complete"], report
        assert not report["findings"]
        assert report["analyzers"]["audit"]["direct_read_initialization"] == {
            "preceding_constant_store": written, "local_stack": 0,
            "outside_or_unresolved": unresolved,
        }, report
        assert "direct_read_initialization" not in report["analyzers"]["hunt"]
        if written:
            verify(cli, worker, host, path, "SAFE")

    # Reserve a real Win64 frame and address a slot through RDX.
    store = bytes.fromhex("c7 02 07 00 00 00")
    load = bytes.fromhex("0f b6 02")
    frame = bytes.fromhex("48 83 ec 28 48 8d 54 24 10")
    leave = bytes.fromhex("48 83 c4 28 c3")
    for code, expected in ((store + load, "SAFE"), (load + store, "UNSAFE")):
        path = root / ("frame-" + expected.lower() + ".exe")
        path.write_bytes(pe(frame + code + leave))
        report, _ = cli_report(cli, path, "--analyzer=audit")
        assert report["verdict"] == expected and report["coverage_complete"], report
        initialized = int(expected == "SAFE")
        assert report["analyzers"]["audit"]["direct_read_initialization"] == {
            "preceding_constant_store": initialized, "local_stack": 1 - initialized,
            "outside_or_unresolved": 0,
        }, report
        findings = [(g["property"], g["verdict"]) for g in report["findings"]]
        assert findings == ([] if initialized else [("uninitialized_read", "UNSAFE")])


def verify_native_indexed_output(cli, host):
    fixtures = (Path(__file__).resolve().parents[3] / "unittests/safety/fixtures"
                / "elf-profiles/binaries/indexed")
    for profile in ("mips-n32", "mipsel-n32", "ppc32", "riscv32-ilp32d", "riscv64-lp64d"):
        for case, verdict, answer in (("append", "SAFE", "YES"), ("caller", "UNKNOWN", "UNKNOWN")):
            path = fixtures / f"{profile}-{case}.elf"
            report, _ = cli_report(cli, path, "--analyzer=audit")
            audit = report["analyzers"]["audit"]
            proof = audit["indexed_read_output"]
            assert audit["state"] == "completed" and report["coverage_complete"], report
            assert proof["verdict"] == report["verdict"] == verdict, (path, report)
            assert proof["reads"] == 1 and proof["unmatched_native"] == 0, (path, proof)
            assert proof["written_before_read"][answer] == proof["reaches_output"][answer] == 1, (path, proof)
            assert proof["returned_storage"] == int(case == "append"), (path, proof)
            assert proof["returned_value"] == 0, (path, proof)
            combined, _ = cli_report(cli, path)
            assert combined["verdict"] == verdict and combined["analyzers"]["audit"] == audit, combined
            assert sdk_reports(host, path, analyzers=("audit",))["audit"] == report

    # Each wrapper contributes one observation beyond the context-free library
    # inventory. LOAD addresses below come from traces of the same native objects.
    source_loads = {
        "ppc32": [("0x100100EC", 12), ("0x10010254", 4)],
        "riscv32-ilp32d": [("0x110EC", 12), ("0x114CC", 4)],
        "riscv64-lp64d": [("0x11170", 12), ("0x11550", 4)],
    }
    for profile in ("mips-n32", "mipsel-n32", *source_loads):
        n32 = profile in ("mips-n32", "mipsel-n32")
        cases = [("lookup", "YES", "YES"), ("lookup-caller", "UNKNOWN", "UNKNOWN"),
                 ("lookup-return-base", "YES", "UNKNOWN"),
                 ("lookup-constant", "UNKNOWN", "UNKNOWN")]
        if n32:
            cases.extend([("copy1", "YES", "YES"), ("copy2", "YES", "YES"),
                          ("copy2-partial", "UNKNOWN", "UNKNOWN"),
                          ("copy2-changed", "UNKNOWN", "UNKNOWN")])
        elif profile.startswith("riscv"):
            cases.append(("lookup-callee-return", "YES", "UNKNOWN"))
        for case, written, output in cases:
            path = fixtures / f"{profile}-{case}.elf"
            report, _ = cli_report(cli, path, "--analyzer=audit")
            audit = report["analyzers"]["audit"]
            q = audit["indexed_read_output"]
            assert report["coverage_complete"] and audit["state"] == "completed", (path, report)
            assert report["verdict"] == q["verdict"] == "UNKNOWN", (path, report)
            site, = q["call_sites"]
            assert (site["written_before_read"], site["reaches_output"]) == (written, output), (path, site)
            assert q["written_before_read"]["YES"] == int(written == "YES"), (path, q)
            assert q["returned_storage"] == q["reaches_output"]["YES"] == int(output == "YES"), (path, q)
            assert sum(q["written_before_read"].values()) == sum(q["reaches_output"].values()) == q["reads"]
            if written == "YES":
                context = site["read_context"]
                assert context["cases"] == (8 if case.startswith("copy") else 16), (path, context)
                loads = [r for body in context["bodies"] for r in body["source_reads"]]
                if n32:
                    copy, move = context["bodies"]
                    assert (copy["function_va"], copy["unreached_loads"], copy["stack_only_loads"]) == (
                        "0x20150", 50 if case == "copy2" else 52, 0)
                    assert (move["function_va"], move["unreached_loads"], move["stack_only_loads"]) == (
                        "0x20600", 6, 2)
                    assert move["source_reads"] == [] and all(r["op_seq"] == 1 for r in loads)
                    expected = [("0x20178", 12), ("0x205EC", 4)]
                    if case == "copy1":
                        expected = [("0x20178", 6), ("0x205EC", 2)]
                    elif case == "copy2":
                        expected = [("0x20178", 6), ("0x205C8", 2), ("0x205D0", 2), ("0x205EC", 2)]
                elif case == "lookup-callee-return":
                    expected = [("0x1111C" if profile == "riscv32-ilp32d" else "0x111A0", 16)]
                else:
                    expected = source_loads[profile]
                assert [(r["read_va"], r["source_cases"]) for r in loads] == expected, (path, loads)
                assert all("also_stack" not in r for r in loads)
                assert all((r["written_before_read"], r["reaches_output"]) == (written, output) for r in loads)
            else:
                assert "read_context" not in site, site
            if case in ("lookup", "copy2"):
                limits = ["--max-call-depth=1", "--max-steps=3"]
                if n32 and case == "lookup":
                    assert (site["function_va"], site["call_va"], site["callee_va"]) == (
                        "0x207E8", "0x20820", "0x20600")
                    assert q["reads"] == 61 and q["written_before_read"]["UNKNOWN"] == 60, (path, q)
                    exact, _ = cli_report(cli, path, "--analyzer=audit", "--max-steps=2666")
                    assert exact["analyzers"]["audit"]["indexed_read_output"]["call_sites"] == [site]
                    limits.append("--max-steps=2665")
                for limit in limits:
                    limited, _ = cli_report(cli, path, "--analyzer=audit", limit)
                    limited_site, = limited["analyzers"]["audit"]["indexed_read_output"]["call_sites"]
                    assert limited_site["written_before_read"] == limited_site["reaches_output"] == "UNKNOWN"
                    assert "read_context" not in limited_site
            combined, _ = cli_report(cli, path)
            assert combined["verdict"] == "UNKNOWN" and combined["analyzers"]["audit"] == audit, combined
            assert sdk_reports(host, path, analyzers=("audit",))["audit"] == report


def verify_indexed_output(cli, worker, host, root):
    # Compiled Win64 routines on an initialized byte array. In the append
    # case the destination is the returned cursor, four bytes past the base.
    store = "c7 01 11 22 33 44 "
    read = "0f b6 04 11 "
    cases = (
        ("return", store + "83 e2 03 " + read + "0f b6 c0 c3", "YES", "YES", "returned_value"),
        ("append", "f7 d2 " + store + "48 8d 41 04 48 83 ca fc 0f b6 54 11 04 88 51 04 c3",
         "YES", "YES", "returned_storage"),
        ("replaced", "4c 89 c0 " + store + "83 e2 03 0f b6 0c 11 41 88 08 41 c6 00 07 c3",
         "YES", "NO", None),
        ("partial", store + "83 e2 07 " + read + "0f b6 c0 c3", "UNKNOWN", "UNKNOWN", None),
        ("transformed", store + "83 e2 03 " + read + "0f b6 c0 83 c0 09 c3", "YES", "UNKNOWN", None),
        ("discarded", store + "83 e2 03 " + read + "b8 01 00 00 00 c3",
         "UNKNOWN", "UNKNOWN", "unmatched_native"),
    )
    for name, code, written, output, evidence in cases:
        path = root / ("indexed-" + name + ".exe")
        path.write_bytes(pe(bytes.fromhex(code)))
        report, _ = cli_report(cli, path, "--analyzer=audit")
        proof = report["analyzers"]["audit"]["indexed_read_output"]
        verdict = "UNKNOWN" if "UNKNOWN" in (written, output) else "SAFE"
        assert report["coverage_complete"] and not report["findings"], report
        assert proof["verdict"] == report["verdict"] == verdict, report
        assert proof["reads"] == 1 and proof["written_before_read"][written] == 1, proof
        assert proof["reaches_output"][output] == 1, proof
        assert sum(proof["reaches_output"].values()) == sum(proof["written_before_read"].values()) == 1
        if evidence:
            assert proof[evidence] == 1, proof
        if name in ("append", "partial"):
            assert sdk_reports(host, path, analyzers=("audit",))["audit"] == report
            combined, _ = cli_report(cli, path)
            assert combined["verdict"] == verdict and combined["analyzers"]["audit"] == report["analyzers"]["audit"]
            if worker:
                with Client(worker) as client:
                    opened = client.call("open", {"path": str(path), "analysis": False, "warm": False})
                    assert opened["status"] == "ok", opened
                    result = client.call("memory_safety_scan", {"analyzer": "audit"}, timeout=90)
                    assert result["status"] == "ok" and result["payload"] == report, result


def verify_cli_options(cli, clean, output):
    run = subprocess.run([cli, "scan", str(clean), "--json", "--analyzer=both", "-o", str(output)],
                         capture_output=True, text=True, timeout=90)
    assert run.returncode == 0 and not run.stdout, run.stderr
    assert output.read_text() == cli_report(cli, clean)[1]
    rejected = subprocess.run([cli, "scan", str(clean), "--analyzer=typo"],
                              capture_output=True, text=True, timeout=90)
    assert rejected.returncode == 1 and "analyzer" in rejected.stderr, rejected

    help_text = subprocess.check_output([cli, "--help"], text=True, timeout=90)
    names = {line.split(" - ", 1)[0].strip() for line in help_text.splitlines()}
    assert "scan" in names and names.isdisjoint({"audit", "hunt"})
    for retired in ("audit", "hunt"):
        run = subprocess.run([cli, retired, str(clean)], capture_output=True, text=True, timeout=90)
        assert run.returncode == 1 and not run.stdout and f"Unknown subcommand '{retired}'" in run.stderr, run


def verify_shared_catalog_scope(cli, host, mixed, catalog):
    # The fixture's puts calls take one argument. Both engines independently
    # report the unmet seven-argument catalog requirement at each call.
    catalog.write_text(json.dumps({"sinks": [{
        "name": "puts", "kind": "format", "fmt": 0,
        "effect": {"min_arity": 7, "max_arity": 7, "formats": ["elf"], "abis": ["sysv"]},
    }]}))
    flag = "--sinks=" + str(catalog)
    report, _ = cli_report(cli, mixed, flag)
    reports = sdk_reports(host, mixed, catalog)
    assert report == reports["both"]
    groups = [group for group in report["findings"] if group["scope"]["sink"] == "puts"]
    assert groups
    for group in groups:
        assert group["property"] == "format_string" and group["verdict"] == "UNKNOWN"
        assert group["scope"]["kind"] == "catalog_call_effects" and group["scope"]["arg_index"] == 0
        assert [row["analyzer"] for row in group["observations"]] == ["audit", "hunt"]
    for name in ("audit", "hunt"):
        merged = [ob["finding"] for group in groups for ob in group["observations"]
                  if ob["analyzer"] == name]
        assert findings(merged) == findings(row for row in observations(reports[name], name) if row["sink"] == "puts")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli")
    parser.add_argument("fixture", type=Path)
    parser.add_argument("--worker")
    parser.add_argument("--sdk", required=True, type=Path)
    args = parser.parse_args()
    host = HostAPI(ctypes.CDLL(str(args.sdk.resolve())))
    with tempfile.TemporaryDirectory(prefix="neverd-safety-scan-") as directory:
        root = Path(directory)
        mixed = root / args.fixture.name
        shutil.copyfile(args.fixture, mixed)
        clean = root / "clean.exe"
        clean.write_bytes(pe(bytes.fromhex("31 c0 c3")))  # xor eax,eax; ret
        incomplete = root / "incomplete.exe"
        incomplete.write_bytes(pe(bytes.fromhex("ff e0")))  # unresolved indirect jump
        for path, expected in ((clean, "SAFE"), (incomplete, "UNKNOWN"), (mixed, "UNSAFE")):
            verify(args.cli, args.worker, host, path, expected)
        # MOV EAX, ESI followed by an unsupported XACQUIRE LOCK XADD.
        refused = root / "refused.exe"
        refused.write_bytes(pe(bytes.fromhex("89 f0 f2 f0 0f c1 07 c3")))
        report, _ = cli_report(args.cli, refused)
        assert report["verdict"] == "UNKNOWN" and not report["coverage_complete"]
        for row in report["analyzers"].values():
            assert row["state"] == "unsupported" and "unsupported instruction at 0x140001002" in row["error"], row
            assert "direct_read_initialization" not in row
        verify_direct_read_initialization(args.cli, args.worker, host, root)
        verify_indexed_output(args.cli, args.worker, host, root)
        verify_native_indexed_output(args.cli, host)
        verify_cli_options(args.cli, clean, root / "report.json")
        verify_shared_catalog_scope(args.cli, host, mixed, root / "catalog.json")


if __name__ == "__main__":
    main()
