"""Independent stdio sessions share analysis, not lifecycle or file authority."""

import concurrent.futures
import contextlib
import hashlib
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time

from analysis_queries import ENTRY, McpSession, elf


class Session(McpSession):
    def start(self):
        self.request("initialize", protocolVersion="2025-11-25",
                     capabilities={}, clientInfo={})
        self.request("notifications/initialized")


class Client(Session):
    def __enter__(self):
        self.process = subprocess.Popen(
            [
                self.server,
                "--file",
                str(self.path),
                "--engine-idle-seconds",
                "2",
                "--trace-engine",
            ],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
        )
        return self

    def __exit__(self, *args):
        try:
            super().__exit__(*args)
        finally:
            self.process.stderr.close()

    def engine(self):
        line = self.process.stderr.readline().strip()
        assert line.startswith("neverd-mcp: engine pid="), line
        return int(line.split("=")[-1])


def concurrent_reads(server, path):
    """Queue a wave before dispatch, without relying on decompilation speed."""
    if os.name != "posix":
        return
    with subprocess.Popen(
        [server, "--file", str(path), "--engine-host", "--trace-engine"],
        stderr=subprocess.PIPE,
        text=True,
    ) as host, contextlib.ExitStack() as stack:
        assert host.stderr.readline().strip() == f"neverd-mcp: listening pid={host.pid}"
        clients = [stack.enter_context(Session(server, path)) for _ in range(22)]
        for c in clients:
            c.start()

        def wave(arguments, name="read_decompilation", **extra):
            # Only the private test host is paused. Each frontend still does
            # its own initialization, JSON parsing and request-ID handling.
            host.send_signal(signal.SIGSTOP)
            try:
                os.waitpid(host.pid, os.WUNTRACED)
                for i, (c, args) in enumerate(zip(clients, arguments)):
                    message = {
                        "jsonrpc": "2.0",
                        "id": 100 + i,
                        "method": "tools/call",
                        "params": {"name": name, "arguments": args, **extra},
                    }
                    print(json.dumps(message), file=c.process.stdin, flush=True)
                time.sleep(0.15)
            finally:
                host.send_signal(signal.SIGCONT)
            replies = []
            for i, c in enumerate(clients[: len(arguments)]):
                r = json.loads(c.process.stdout.readline())
                assert r["id"] == 100 + i, r
                replies.append(r["result"])
            count = 0
            executions = []
            while count < len(arguments):
                line = host.stderr.readline()
                assert line, "missing dispatch counters"
                if line.startswith("neverd-mcp: requests="):
                    _, n, m = line.split()
                    count += int(n.split("=")[1])
                    executions.append(int(m.split("=")[1]))
            assert count == len(arguments)
            return replies, executions

        full = {"address": ENTRY, "representation": "c", "exact": True}
        reordered = dict(reversed(list(full.items())))
        results, batches = wave([full, reordered] * 11)
        assert not results[0]["isError"] and results == [results[0]] * 22
        # A slow frontend may miss the wave. Each batch must still run once.
        runs = sum(batches)
        assert runs < 22, f"expected shared execution, got {runs}/22"
        assert all(n == 1 for n in batches), batches
        print(f"22 identical reads: {runs} engine call(s)")
        # A late repeat is a new execution. Pages, exact spelling and
        # expected revision must all participate in identifying a request.
        repeat, batches = wave([full])
        assert batches == [1] and repeat == results[:1]
        # Large client metadata is local; both streams remain reusable.
        large, _ = wave([full, full], _meta={"pad": "x" * (256 * 1024)})
        assert large == results[:2]
        different = [
            full,
            # Include the prelude so a one-line page stays one engine
            # request. Otherwise the frontend asks for the definition too.
            dict(full, limit=1, prelude=True),
            dict(full, exact=False),
            dict(full, expected_revision="999"),
        ]
        mixed, batches = wave(different * 5)
        # Exact spelling is local presentation. The two backend pages
        # differ, and none of the five revision errors may be combined.
        assert sum(batches) >= 7 and mixed[:4] * 5 == mixed
        assert mixed[0] == results[0] and mixed[1] != mixed[0]
        assert not mixed[2]["isError"] and mixed[3]["isError"]
        metadata, batches = wave([{}] * 22, "project_metadata")
        assert sum(batches) == 22 and all(not r["isError"] for r in metadata)
        # Each name and its exact index page travel together. The host sees
        # one request per stdio call, never a second wave for the same read.
        named = {"address": "loc_400079", "source": "index", "direction": "from"}
        labels, batches = wave([named] * 22, "list_xrefs")
        assert not labels[0]["isError"] and labels == [labels[0]] * 22, labels
        assert sum(batches) < 22 and all(n == 1 for n in batches), batches
        print(f"22 indexed label reads: {sum(batches)} engine call(s)")
        again, batches = wave([named], "list_xrefs")
        assert batches == [1] and again == labels[:1], batches
        numeric = dict(named, address="0x400079")
        exact, _ = wave([numeric], "list_xrefs")
        assert exact == again, exact
        stale = dict(named, expected_revision="999")
        unknown = dict(named, address="no_such_label")
        errors, batches = wave([stale, unknown] * 11, "list_xrefs")
        assert sum(batches) == 22 and all(r["isError"] for r in errors), errors
        assert errors[:2] * 11 == errors and errors[0] != errors[1], errors
        paged, batches = wave(
            [named, dict(named, offset=1), dict(named, direction="to")] * 7,
            "list_xrefs",
        )
        assert paged[:3] * 7 == paged and paged[0] == labels[0], paged
        assert json.loads(paged[1]["content"][0]["text"])["offset"] == 1
        assert json.loads(paged[2]["content"][0]["text"])["columns"][0] == "from"
        # Also verify the implicit first page independently of dispatch counts.
        page = clients[0].request(
            "tools/call", name="read_decompilation", arguments=dict(full, limit=1)
        )
        assert not page["isError"], page
        text = page["content"][0]["text"]
        header, body = text.split("\n", 1)
        header = json.loads(header)
        assert header.get("offset", 0) == header.get("prelude_lines", 0)
        first_body = results[0]["content"][0]["text"].split("\n", 1)[1]
        assert body == first_body.splitlines(True)[0]
        # This trace belongs to the shared host, not a stdio frontend.
        # Two quiet intervals with no intervening requests cause one purge.
        time.sleep(2.25)
        assert clients[0].call("project_metadata")["function_inventory"] == "discovered"
        stack.close()
        assert host.wait(timeout=10) == 0
        trace = host.stderr.read().splitlines()
        assert trace.count("neverd-mcp: idle purge") == 1, trace
        assert trace[-1].startswith("neverd-mcp: requests="), trace


def inventory(server, path):
    # A call followed by two returns. The only direct call is at ENTRY.
    path.write_bytes(elf(bytes.fromhex("e801000000 c3 c3")))
    with Client(server, path) as a, Client(server, path) as b:
        a.start()
        b.start()
        assert a.engine() == b.engine()
        first = a.call("inspect_binary_overview", limit=1)
        assert first["metadata"]["function_inventory"] == "initial", first
        assert first["metadata"]["function_count"] == first["functions"]["total"]
        assert b.call("project_metadata")["function_inventory"] == "initial"
        found = b.call("list_functions", limit=1)
        later = a.call("inspect_binary_overview", limit=1)
        assert later["metadata"]["function_inventory"] == "discovered", later
        assert later["metadata"]["function_count"] == found["total"]
        for direction, address, expected in (
            ("from", ENTRY, "0x40007e"),
            ("to", "0x40007e", ENTRY),
        ):
            refs = a.call(
                "list_xrefs", address=address, direction=direction, source="index", limit=1
            )
            assert refs["source"] == "index" and refs["rows"][0][0] == expected, refs
            page = b.call(
                "list_xrefs", address=address, direction=direction, source="index", offset=1
            )
            assert page["total"] == refs["total"] == 1 and page["rows"] == [], page
        inside = a.call(
            "list_xrefs", address="0x400079", direction="from", source="index"
        )
        assert not inside["rows"], inside
        label = b.call(
            "list_xrefs", address="loc_400079", direction="from", source="index"
        )
        assert label == inside, (label, inside)
        missing = a.request(
            "tools/call", name="list_xrefs",
            arguments={"address": "no_such_label", "source": "index"},
        )
        assert missing["isError"], missing
        regular = a.call("list_xrefs", address=ENTRY, direction="from")
        assert regular["rows"][0][0] == "0x40007e", regular


def entry_references(server, directory):
    # A fall-through at an unsized entry must not hide the following CALL.
    path = directory / "first-instruction.elf"
    path.write_bytes(elf(bytes.fromhex("55 e801000000 c3 c3")))
    with Session(server, path) as c:
        c.start()
        first = c.call("list_xrefs", address=ENTRY, direction="from")
        assert first["total"] == 0 and not first["rows"], first
        assert c.call("list_xrefs", address=ENTRY, direction="from") == first
        metadata = c.request("resources/read", uri="neverd://project/metadata")
        raw = json.loads(metadata["contents"][0]["text"])
        scans = raw["payload"]["browse_cache"].get("entry_reference_scans")
        assert scans == 1, f"two entry reads must share one SDK scan: {scans}"
        second = c.call("list_xrefs", address="0x400079", direction="from")
        assert second["rows"][0][:2] == ["0x40007f", "call"], second
        # Decoding the body must leave the first answer unchanged.
        assert c.call("list_xrefs", address=ENTRY, direction="from") == first

    # No branch does not imply no reference. Keep RIP-relative and indirect
    # memory operands, and retain control transfers at the entry itself.
    for name, code, target, kind in (
        ("load", "8b0501000000 c3 78000000", "0x40007f", "read"),
        ("indirect", "ff1502000000 90 c3 8000400000000000", "0x400080", "read"),
        ("jump", "eb01 90 c3", "0x40007b", "jump"),
    ):
        path = directory / f"{name}.elf"
        path.write_bytes(elf(bytes.fromhex(code)))
        with Session(server, path) as c:
            c.start()
            refs = c.call("list_xrefs", address=ENTRY, direction="from")
            assert refs["rows"][0][:2] == [target, kind], refs


def main(server):
    with tempfile.TemporaryDirectory() as temp, contextlib.ExitStack() as stack:
        entry_references(server, Path(temp))
        inventory(server, Path(temp) / "inventory.elf")
        path = Path(temp) / "shared sample.elf"
        other = Path(temp) / "copy.elf"
        data = elf(bytes.fromhex("b807000000 c3"))
        path.write_bytes(data)
        other.write_bytes(data)
        concurrent_reads(server, path)
        # Start the first client alone so that we know which process
        # launched the engine. Then exercise the other 21 all at once.
        launcher = stack.enter_context(Client(server, path))
        launcher.start()
        old = launcher.engine()
        clients = [stack.enter_context(Client(server, path)) for _ in range(21)]

        def query(client):
            client.start()
            assert (
                client.call("project_metadata")["sha256"]
                == hashlib.sha256(data).hexdigest()
            )
            return client.engine()

        with concurrent.futures.ThreadPoolExecutor(22) as pool:
            owners = set(pool.map(query, clients))
            assert owners == {old}, owners
            # The original launcher can leave while the peers are alive.
            launcher.process.stdin.close()
            assert launcher.process.wait(timeout=5) == 0
            peer = clients[0]
            assert (
                peer.call("project_metadata")["sha256"]
                == hashlib.sha256(data).hexdigest()
            )
            with Client(server, other) as separate:
                assert query(separate) != old
            # This client has a different generation of the same path.
            path.write_bytes(elf(bytes.fromhex("31c0 c3")))
            with Client(server, path) as fresh:
                fresh.start()
                assert fresh.engine() != old
                assert (
                    fresh.call("project_metadata")["sha256"]
                    != hashlib.sha256(data).hexdigest()
                )
            time.sleep(2.5)
            assert peer.request("ping") == {}
            # A sleeping session must not silently switch to the new input.
            refused = peer.request("tools/call", name="project_metadata", arguments={})
            assert refused["isError"], refused
            with Client(server, other) as parked:
                before = query(parked)
                time.sleep(2.5)
                assert parked.request("ping") == {}
                assert (
                    parked.call("project_metadata")["sha256"]
                    == hashlib.sha256(data).hexdigest()
                )
                assert parked.engine() != before
    print("PASS: shared file engines, independent sessions and idle recovery")


if __name__ == "__main__":
    main(sys.argv[1])
