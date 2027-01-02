"""Exercise the Harness's worker and external MCP against the same real SDK."""

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "neverd-worker/tests"))
from transport_test import Client  # noqa: E402


QUERIES = {
    "symbolic_explore",
    "concolic_execute",
    "simplify_expression",
    "solve_constraints",
    "optimize_llvm_ir",
}
GUEST_QUERIES = {"emulate_process", "emulate_driver_init"}
ENTRY = "0x400078"


def elf(code, kind=2, base=0x400000, interpreter=None):
    """A freestanding x86-64 ELF64 with one RX segment, an executable or, as
    kind 3 at base 0, position independent, optionally naming an interpreter;
    never executed on the host."""
    path = b"" if interpreter is None else interpreter.encode() + b"\0"
    headers = 1 if interpreter is None else 2
    start = 64 + 56 * headers
    size = start + len(path) + len(code)
    segments = b""
    if interpreter is not None:
        segments += struct.pack(
            "<IIQQQQQQ", 3, 4, start, base + start, base + start, len(path), len(path), 1
        )
    segments += struct.pack("<IIQQQQQQ", 1, 5, 0, base, base, size, size, 4096)
    return (
        struct.pack(
            "<16sHHIQQQIHHHHHH",
            b"\x7fELF\x02\x01\x01",
            kind,
            62,
            1,
            base + start + len(path),
            64,
            0,
            0,
            64,
            56,
            headers,
            64,
            0,
            0,
        )
        + segments
        + path
        + code
    )


def interpreter(message):
    """A position-independent interpreter that writes message and exits 0
    without entering its program."""
    # write(1, message, n) addressed from rip, then exit(0); message follows.
    code = (
        bytes.fromhex("bf01000000 488d35")
        + struct.pack("<i", 21)
        + bytes.fromhex("ba")
        + struct.pack("<I", len(message))
        + bytes.fromhex("b801000000 0f05 31ff b83c000000 0f05")
    )
    assert len(code) == 33
    return elf(code + message, kind=3, base=0)


class McpSession:
    def __init__(self, server, path):
        self.server = server
        self.path = path
        self.serial = 0

    def __enter__(self):
        self.process = subprocess.Popen(
            [self.server, "--file", str(self.path)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            text=True,
            encoding="utf-8",
        )
        return self

    def __exit__(self, *_):
        self.process.stdin.close()
        self.process.wait(timeout=10)
        self.process.stdout.close()
        assert self.process.returncode == 0, self.process.returncode

    def request(self, method, **params):
        self.serial += 1
        message = {"jsonrpc": "2.0", "method": method, "params": params}
        if not method.startswith("notifications/"):
            message["id"] = self.serial
        print(json.dumps(message), file=self.process.stdin, flush=True)
        if "id" in message:
            reply = json.loads(self.process.stdout.readline())
            assert reply["id"] == self.serial and "result" in reply, reply
            return reply["result"]

    def open_tools(self):
        self.request(
            "initialize",
            protocolVersion="2025-11-25",
            capabilities={},
            clientInfo={"name": "neverd-harness", "version": "0.1"},
        )
        self.request("notifications/initialized")
        return self.request("tools/list")

    def start(self):
        return check_catalog(self.open_tools())

    def call(self, name, *, error=False, **args):
        result = self.request("tools/call", name=name, arguments=args)
        return report(name, result, error)


class WorkerSession:
    """The native provider opens the given identity and calls a named tool."""

    def __init__(self, worker, path):
        self.client = Client(worker)
        self.path = path

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.client.__exit__(*exc)

    def request(self, operation, **args):
        reply = self.client.call(operation, args, timeout=30)
        assert reply["status"] == "ok", reply
        return reply["payload"]

    def start(self):
        identity = sha256(self.path.read_bytes()).hexdigest()
        offered = check_catalog(
            self.request("analysis_tools_open", path=str(self.path.resolve()), sha256=identity)
        )
        capabilities = set(self.client.hello["capabilities"])
        assert offered == capabilities & (QUERIES | GUEST_QUERIES), capabilities
        return offered

    def call(self, name, *, error=False, **args):
        result = self.request("analysis_tool_call", name=name, arguments=args)
        return report(name, result, error)


def check_catalog(listing):
    catalog = {t["name"]: t for t in listing["tools"]}
    assert not QUERIES - catalog.keys(), sorted(QUERIES - catalog.keys())
    offered = (QUERIES | GUEST_QUERIES) & catalog.keys()
    for name in offered:
        assert catalog[name]["annotations"]["readOnlyHint"]
        assert not catalog[name]["inputSchema"]["additionalProperties"]
    return offered


def report(name, result, error):
    assert result["isError"] == error, (name, result)
    return json.loads(result["content"][0]["text"])


def file_only(session, server, image):
    # Use the spelling supplied by the client. On macOS /var/... is a
    # suffix of /private/var/..., so replacing it first leaves "/private".
    data = b"Not an image: just data\n"
    image.write_bytes(data)
    with session(server, image) as nd:
        if session is WorkerSession:
            listing = nd.request(
                "analysis_tools_open", path=str(image.absolute()), sha256=sha256(data).hexdigest()
            )
        else:
            listing = nd.open_tools()
        names = {entry["name"] for entry in listing["tools"]}
        assert "solve_constraints" in names, (
            f"{session.__name__}: missing solve_constraints; check the loaded SDK "
            "for neverd_solve_constraints_json_v2"
        )
        assert (QUERIES | GUEST_QUERIES) & names == {
            "simplify_expression", "solve_constraints", "optimize_llvm_ir"
        }, names
        solved = nd.call("solve_constraints", expression="x + 1 == 0", width=8, models=2)
        assert solved["status"] == "sat" and solved["exhausted"] is True, solved
        assert solved["models"] == [[{"name": "x", "width": 8, "value": "0xff"}]], solved
        failure = nd.call("project_metadata")["load_error"]
        assert "/" not in failure and "\\" not in failure, failure


def reading_views(nd):
    """Exercise the same read-only routes through both Harness providers."""
    for view in ("fast", "asm", "asm-att", "asm-c", "asm-c-att"):
        args = dict(address=ENTRY, representation=view, format="json")
        # In assembly mode put the reference at the end of the first page
        # and its definition on the next one, through both providers.
        first = nd.call("read_decompilation", **args, limit=2 if view == "fast" else 4)
        rest = nd.call(
            "read_decompilation", **args, offset=first["next_offset"],
            expected_revision=first["revision"],
        )
        assert not first["complete"] and rest["complete"], (first, rest)
        assert first["representation"] == rest["representation"] == view
        body = first["text"] + rest["text"]
        if view == "fast":
            assert "return" in body and "__asm" not in body, body
            assert "naked" not in body, body
        else:
            assert first["dialect"] == "c" and "__asm" in body, first
            attribute = ("__attribute__((naked))" if view.endswith("-att")
                         else "__declspec(naked)")
            assert body.startswith(attribute + " "), body
            assert ("%edi" in body) == view.endswith("-att"), body
            label = (".L" if view.endswith("-att") else "") + "loc_400083"
            assert "jne " + label in first["text"] and label + ":" in rest["text"], body
            assert body.count(label + ":") == 1, body
            assert body.index(label + ":") < body.index("xor"), body
            assert "jne 0x" not in body, body
        refused = nd.call(
            "read_decompilation", **args, source_options={"symbolic": True}, error=True
        )
        assert refused["error"]["code"] == "invalid_request", refused


def analysis(session, server, image):
    # int f(int x) { if (x == 7) return 1; return 0; }
    original = elf(bytes.fromhex("83ff07 7506 b801000000 c3 31c0 c3"))
    image.write_bytes(original)
    with session(server, image) as nd:
        nd.start()
        paths = nd.call("symbolic_explore", address=ENTRY, include_expressions=True)
        assert paths["reportedPaths"] == 2 and paths["complete"], paths
        assert all("predicate" in p for p in paths["paths"]), paths
        limited = nd.call("symbolic_explore", address=ENTRY, max_steps=1)
        assert not limited["complete"], limited
        seed = {"offset": 56, "bytes": 8, "value": "0x1000000000000007"}
        trace = nd.call("concolic_execute", address=ENTRY, register_seeds=[seed])
        assert trace["trace_complete"] and not trace["exhaustive"], trace
        assert trace["initial_seed"][0]["value"] == seed["value"], trace
        assert any(f["replay_status"] == "verified" for f in trace["flips"]), trace
        nd.call("concolic_execute", error=True, address=ENTRY, register_seeds=[seed, seed])
        simplified = nd.call("simplify_expression", expression="(x ^ y) + 2*(x & y)", width=32)
        assert simplified["changed"] and simplified["costAfter"] < simplified["costBefore"], (
            simplified
        )
        nd.call("simplify_expression", error=True, expression="x + (")
        sat = nd.call("solve_constraints", expression="x + 1 == 0 && x > 0", width=64)
        assert sat["status"] == "sat", sat
        assert sat["model"] == [{"name": "x", "width": 64, "value": "0xffffffffffffffff"}], sat
        unsat = nd.call("solve_constraints", expression="x == 3 && x == 4", width=8)
        assert unsat["status"] == "unsat" and "model" not in unsat, unsat
        # An odd factor is invertible: asked for two models, the answer lists
        # one and proves there is no other.
        unique = nd.call("solve_constraints", expression="x * 3 == 7", width=8, models=2)
        assert unique["status"] == "sat" and unique["exhausted"] is True, unique
        assert [model[0]["value"] for model in unique["models"]] == ["0xad"], unique
        nd.call("solve_constraints", error=True, expression="x ==")
        module = "define i32 @id(i32 %x) { %y = add i32 %x, 0\nret i32 %y }"
        ir = nd.call("optimize_llvm_ir", ir=module)
        assert ir["changed"] and "ret i32 %x" in ir["outputIR"], ir
        nd.call("optimize_llvm_ir", error=True, ir="not a module")
        # The single-function module must retain the schema its per-function
        # metadata depends on. Edit only the copy, then reread the original.
        view = dict(
            address=ENTRY, representation="llvm", format="json", prelude=True, exact=True
        )
        module_page = nd.call("read_decompilation", **view)
        original_ir = module_page["text"]
        edited = original_ir.replace("ret i64 1", "ret i64 9", 1)
        assert edited != original_ir, original_ir
        stale = nd.call("optimize_llvm_ir", ir=edited, expected_revision="stale", error=True)
        assert stale["error"]["code"] == "stale_revision", stale
        optimized = nd.call("optimize_llvm_ir", ir=edited, expected_revision=module_page["revision"])
        assert "i64 9" in optimized["outputIR"], optimized
        assert nd.call("read_decompilation", **view)["text"] == original_ir
        args = {"address": ENTRY, "representation": "llvmc", "format": "json"}
        base = nd.call("read_decompilation", **args)
        options = {
            "symbolic": True,
            "llvm_optimization": "custom",
            "llvm_passes": ["instcombine", "dce"],
        }
        variant = nd.call("read_decompilation", **args, source_options=options)
        assert variant["source_options"] == options and variant["text"], variant
        assert nd.call("read_decompilation", **args)["text"] == base["text"]
        reading_views(nd)
    assert image.read_bytes() == original


def emulation(session, server, image, enabled):
    # Linux x64 process: exit(7). No host processes or libraries in the guest.
    image.write_bytes(elf(bytes.fromhex("bf07000000 b83c000000 0f05")))
    profile = "linux-elf64-v1"
    with session(server, image) as nd:
        offered = nd.start()
        assert ("emulate_process" in offered) == enabled, offered
        if not enabled:
            assert not GUEST_QUERIES & offered, offered
        run = nd.call("emulate_process", profile=profile, backend="unicorn", error=not enabled)
        if enabled:
            assert run["stop_reason"] == "exited" and run["exit_status"] == 7, run
            stop = nd.call(
                "emulate_process", profile=profile, backend="unicorn", instruction_limit=1
            )
            assert stop["stop_reason"] == "instruction_limit", stop
        else:
            assert "disabled" in str(run), run
        nd.call("emulate_driver_init", error=True)
        if enabled:
            # read(0, rsp, 64); write(1, rsp, n); exit(0): the declared pipe
            # holds stdin, then end of file; without stdin the read stops.
            image.write_bytes(elf(bytes.fromhex(
                "4883ec40 31ff 4889e6 ba40000000 31c0 0f05 89c2 bf01000000"
                " 4889e6 b801000000 0f05 31ff b83c000000 0f05")))
        with session(server, image) as echo:
            echo.start()
            if enabled:
                run = echo.call("emulate_process", profile=profile, backend="unicorn",
                                stdin="flag{pipe}\n")
                assert run["stop_reason"] == "exited" and run["stdout"] == "flag{pipe}\n", run
                raw = echo.call("emulate_process", profile=profile, backend="unicorn",
                                stdin_hex="00ff")
                assert raw["stdout_hex"] == "00ff", raw
                silent = echo.call("emulate_process", profile=profile, backend="unicorn")
                assert silent["stop_reason"] == "unsupported_service", silent
                assert "standard input" in silent["diagnostic"], silent
        if enabled:
            # time(NULL); exit with bits 8-15 of it: the guest's realtime
            # clock reads 2026-01-01 00:00:00 UTC unless unix_time names
            # another time.
            image.write_bytes(elf(bytes.fromhex(
                "b8c9000000 31ff 0f05 c1e808 0fb6f8 b83c000000 0f05")))
        with session(server, image) as clock:
            clock.start()
            if enabled:
                run = clock.call("emulate_process", profile=profile, backend="unicorn")
                assert run["exit_status"] == (1767225600 >> 8) & 0xFF, run
                run = clock.call("emulate_process", profile=profile, backend="unicorn",
                                 unix_time=1234567890)
                assert run["exit_status"] == (1234567890 >> 8) & 0xFF, run
        image.write_bytes(b"changed")
        refused = nd.call("emulate_process", profile=profile, error=True)
        assert refused["error"]["code"] == "input_changed", refused
    if enabled:
        dynamic(session, server, image)


def dynamic(session, server, image):
    # A dynamically linked program runs the interpreter it names, which the
    # worker reads under the Linux library root, from a library directory
    # only, and only as an ELF file of the program's architecture.
    exit_code = bytes.fromhex("31ff b83c000000 0f05")
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        for name, data in (
            ("lib64/ld-fixture.so.1", interpreter(b"interpreter\n")),
            ("lib64/ld-text.so.1", b"no ELF file"),
            ("srv/ld-fixture.so.1", interpreter(b"private\n")),
        ):
            (root / name).parent.mkdir(parents=True, exist_ok=True)
            (root / name).write_bytes(data)
        saved = os.environ.get("NEVERD_LINUX_LIBRARY_ROOT")
        os.environ["NEVERD_LINUX_LIBRARY_ROOT"] = directory
        try:
            for path, refusal in (
                ("/lib64/ld-fixture.so.1", None),
                ("/srv/ld-fixture.so.1", "is not in a directory"),
                ("/lib64/../srv/ld-fixture.so.1", "is not in a directory"),
                ("/lib64/ld-text.so.1", "is not an x86_64 ELF file"),
            ):
                image.write_bytes(elf(exit_code, interpreter=path))
                with session(server, image) as nd:
                    nd.start()
                    run = nd.call(
                        "emulate_process",
                        profile="linux-elf64-v1",
                        backend="unicorn",
                        error=refusal is not None,
                    )
                    if refusal is None:
                        assert run["stop_reason"] == "exited", run
                        assert run["exit_status"] == 0, run
                        assert run["stdout"] == "interpreter\n", run
                    else:
                        assert refusal in json.dumps(run), (path, run)
        finally:
            if saved is None:
                del os.environ["NEVERD_LINUX_LIBRARY_ROOT"]
            else:
                os.environ["NEVERD_LINUX_LIBRARY_ROOT"] = saved


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("server")
    parser.add_argument("--guest", choices=("unicorn", "disabled", "skip"), default="skip")
    parser.add_argument("--driver", type=Path)
    parser.add_argument("--worker")
    args = parser.parse_args()
    providers = [(McpSession, args.server)]
    if args.worker:
        providers.append((WorkerSession, args.worker))
    for session, server in providers:
        if args.driver:
            with session(server, args.driver) as nd:
                offered = nd.start()
                assert GUEST_QUERIES <= offered, offered
                result = nd.call("emulate_driver_init")
                assert result["stop_reason"] == "returned" and result["scenario_success"], (
                    result
                )
                assert result["nt_status"] == 0, result
        else:
            with tempfile.TemporaryDirectory() as directory:
                path = Path(directory)
                file_only(session, server, path / "notes.dat")
                analysis(session, server, path / "branch.elf")
                if args.guest != "skip":
                    emulation(session, server, path / "exit.elf", args.guest == "unicorn")
        print(session.__name__, "analysis queries passed")
