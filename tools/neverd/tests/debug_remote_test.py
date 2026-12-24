#!/usr/bin/env python3
"""The debug command against GDB remote stubs.

A stub this test serves, on a local socket and as a command on its standard
input and output, checks the command's operations, reports and failures on
every host. Where the host has lldb-server or gdbserver and a C compiler,
programs of the test's own run under the real stub as well: breakpoints by
function name, memory by symbol name, a step from a breakpoint, the line of
pseudocode at a stop, a watchpoint, the exit status, and a function of a
shared library found by the dynamic linker's list.
"""
import glob
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "neverd-worker" / "tests"))
from native_mapping_test import native_elf

BIAS = 0x1000
POSIX = os.name != "nt"


def escape(data):
    out = bytearray()
    for byte in data:
        if byte in b"#$}*":
            out += bytes([0x7D, byte ^ 0x20])
        else:
            out.append(byte)
    return bytes(out)


class Target:
    """A stub's program: registers as GDB describes them, memory, one breakpoint.

    A byte of its memory is its run flag: while it is set, the program runs
    until it is interrupted. Its shared-library list is refused until the
    program stands at its entry, as a dynamic linker has listed nothing
    before.
    """

    BASE = 0x402000
    RUN_FLAG = 0x402010

    def __init__(self, entry):
        self.entry = entry
        self.rax, self.rip, self.eflags = 7, entry + 0x40, 0x246
        self.memory = bytearray(range(64))
        self.memory[self.RUN_FLAG - self.BASE] = 0
        self.breakpoint = None
        self.hits = 0
        self.running = False
        self.packets = []

    def description(self):
        return (b'<?xml version="1.0"?><target><architecture>i386:x86-64'
                b'</architecture><feature name="org.gnu.gdb.i386.core">'
                b'<reg name="rax" bitsize="64" type="int64"/>'
                b'<!--reg name="hidden" bitsize="64"/-->'
                b'<reg name="rip" bitsize="64" type="code_ptr"/>'
                b'<reg name="eflags" bitsize="32" type="i386_eflags"/>'
                b'<reg name="st0" bitsize="80" type="i387_ext"/>'
                b'</feature></target>')

    def libraries(self):
        return (b'<library-list-svr4 version="1.0">'
                b'<library name="/lib/ld.so" lm="0x1" l_addr="0x7f0000000000" l_ld="0x2"/>'
                b'<library name="/opt/lib/tiny.elf" lm="0x3" l_addr="0x%x" l_ld="0x4"/>'
                b'</library-list-svr4>' % BIAS)

    def part(self, packet, data):
        offset, length = (int(value, 16) for value in packet.rsplit(":", 1)[1].split(","))
        piece = data[offset:offset + length]
        return (b"l" if offset + length >= len(data) else b"m") + escape(piece)

    def interrupted(self):
        """The stop an interrupt byte gives a running program, or nothing."""
        if not self.running:
            return None
        self.running = False
        return b"T02thread:01;"

    def answer(self, packet):
        """The reply to a packet; None while the program runs on."""
        self.packets.append(packet)
        if packet.startswith("qSupported"):
            return (b"PacketSize=1000;qXfer:features:read+;QStartNoAckMode+;"
                    b"qXfer:auxv:read+;qXfer:libraries-svr4:read+")
        if packet == "vCont?":
            return b"vCont;c;C;s;S"
        if packet.startswith("qXfer:features:read:target.xml:"):
            return self.part(packet, self.description())
        if packet.startswith("qXfer:auxv:read::"):
            words = [3, 0x400040, 9, self.entry, 0, 0]
            return self.part(packet, b"".join(word.to_bytes(8, "little") for word in words))
        if packet.startswith("qXfer:libraries-svr4:read::"):
            return self.part(packet, self.libraries()) if self.rip == self.entry else b"E01"
        if packet == "g":
            return (self.rax.to_bytes(8, "little") + self.rip.to_bytes(8, "little") +
                    self.eflags.to_bytes(4, "little")).hex().encode() + b"x" * 20
        if packet.startswith("P0="):
            self.rax = int.from_bytes(bytes.fromhex(packet[3:]), "little")
            return b"OK"
        if packet.startswith("m"):
            address, length = (int(value, 16) for value in packet[1:].split(","))
            if not self.BASE <= address <= address + length <= self.BASE + len(self.memory):
                return b"E01"
            return self.memory[address - self.BASE:address - self.BASE + length].hex().encode()
        if packet.startswith("M"):
            where, data = packet[1:].split(":")
            address = int(where.split(",")[0], 16)
            self.memory[address - self.BASE:address - self.BASE + len(data) // 2] = bytes.fromhex(data)
            return b"OK"
        if packet.startswith("Z0,"):
            self.breakpoint = int(packet.split(",")[1], 16)
            return b"OK"
        if packet.startswith("z0,"):
            self.breakpoint = None
            return b"OK"
        if packet == "vCont;c":
            if self.memory[self.RUN_FLAG - self.BASE]:
                self.running = True
                return None
            if self.breakpoint is not None and self.rip != self.breakpoint and not self.hits:
                self.hits += 1
                self.rip = self.breakpoint
                # No program counter in the reply: the command reads it.
                return b"T05thread:01;swbreak:;"
            return b"W2a"
        if packet.startswith("vCont;s"):
            # A step where a breakpoint stands traps there again.
            if self.rip != self.breakpoint:
                self.rip += 1
            return b"T05thread:01;"
        if packet == "qfThreadInfo":
            return b"m01"
        if packet == "qsThreadInfo":
            return b"l"
        if packet in ("Hg1", "D", "k"):
            return b"OK"
        if packet == "?":
            return b"T05thread:01;"
        return b""


def serve(target, read, write):
    """One session of the protocol over a byte stream."""
    acknowledging, pending = True, b""

    def send(reply):
        write(b"$" + reply + b"#" + b"%02x" % (sum(reply) & 0xFF))

    while True:
        data = read()
        if not data:
            return
        pending += data
        while pending:
            start, end = pending.find(b"$"), pending.find(b"#")
            if b"\x03" in pending[:start if start >= 0 else len(pending)]:
                stop = target.interrupted()
                if stop:
                    send(stop)
            if start < 0:
                pending = b""
                break
            if end < start or len(pending) < end + 3:
                pending = pending[start:]
                break
            packet = pending[start + 1:end].decode("latin-1")
            pending = pending[end + 3:]
            if acknowledging:
                write(b"+")
            reply = target.answer(packet)
            if packet == "QStartNoAckMode":
                reply, acknowledging = b"OK", False
            if reply is not None:
                send(reply)
            if packet == "k":
                return


class Stub(threading.Thread):
    """A stub that listens on a local socket for one session."""

    def __init__(self, entry):
        super().__init__(daemon=True)
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(1)
        self.port = self.listener.getsockname()[1]
        self.target = Target(entry)
        self.start()

    @property
    def packets(self):
        return self.target.packets

    def run(self):
        connection, _ = self.listener.accept()
        with connection:
            serve(self.target, lambda: connection.recv(4096), connection.sendall)


def serve_stdio(entry):
    """The same stub as a command: the protocol on standard input and output."""
    serve(Target(entry), lambda: os.read(0, 4096), lambda data: os.write(1, data))


def debug(cli, *args, success=True, json_output=True):
    result = subprocess.run([cli, "debug", *map(str, args)], capture_output=True,
                            encoding="utf-8", timeout=60)
    assert (result.returncode == 0) == success, (args, result.returncode, result.stdout, result.stderr)
    return json.loads(result.stdout) if json_output else result


def in_order(packets, wanted):
    position = 0
    for packet in packets:
        if position < len(wanted) and packet == wanted[position]:
            position += 1
    return position == len(wanted)


def served(cli, directory):
    data, link_entry = native_elf(False, 0x400000)
    binary = Path(directory) / "tiny.elf"
    binary.write_bytes(data)
    entry = link_entry + BIAS
    # The file's one function is `return 7;`, a statement made from its ret.
    line = {"anchor": "next", "line": 6, "text": "return 7;"}

    stub = Stub(entry)
    report = debug(cli, "--json", "--connect", f"127.0.0.1:{stub.port}", "--binary", binary, "--do",
                   f"state; regs; regs all; break {hex(entry)}; continue; mem 0x402000 4; "
                   "wmem 0x402000 2a00ff00; mem 0x402000 4; wreg rax 0x1234; reg rax; threads; "
                   "thread 1; step; breakpoints; continue")
    stub.join(10)
    assert report["architecture"] == "i386:x86-64", report
    # The stub says no byte order: the program's header does.
    assert (report["byte_order"], report["byte_order_from"]) == ("little", "binary"), report
    assert (report["load_bias"], report["load_bias_from"]) == (hex(BIAS), "auxv"), report
    assert "at_end" not in report, report
    (state, general, every, placed, hit, before, written, after, wreg, rax, threads, thread, step,
     points, end) = report["operations"]
    # Past the function: no name, and no line of pseudocode.
    assert state["stop"] == {"kind": "stopped", "pc": hex(entry + 0x40), "signal": 5,
                             "signal_name": "SIGTRAP", "thread": "0x1"}, state
    # The general registers leave the floating one out; a commented one is none.
    assert [row["name"] for row in general["registers"]] == ["rax", "rip", "eflags"], general
    assert [row["name"] for row in every["registers"]] == ["rax", "rip", "eflags", "st0"], every
    assert every["registers"][3]["value"] is None, every
    assert general["registers"][2] == {"bits": 32, "bytes": "46020000", "name": "eflags",
                                       "value": "0x246"}, general
    function = placed["symbol"]
    assert placed["address"] == hex(entry) and function, placed
    assert hit["stop"] == {"kind": "stopped", "pc": hex(entry), "pseudocode": line,
                           "reason": "breakpoint", "signal": 5, "signal_name": "SIGTRAP",
                           "symbol": function, "thread": "0x1"}, hit
    assert before["bytes"] == "00010203" and after["bytes"] == "2a00ff00", (before, after)
    assert rax["registers"][0]["value"] == "0x1234", rax
    assert threads["threads"] == ["0x1"], threads
    # The step leaves the breakpoint: lifted, stepped, set again.
    assert step["stop"]["pc"] == hex(entry + 1) and step["stop"]["symbol"] == function + "+0x1", step
    assert step["stop"]["pseudocode"] == line, step
    assert in_order(stub.packets, [f"z0,{entry:x},1", "vCont;s:1", f"Z0,{entry:x},1", "vCont;c"]), \
        stub.packets
    assert points["points"] == [{"address": hex(entry), "kind": "break", "size": 1,
                                 "symbol": function}], points
    assert end["stop"] == {"kind": "exited", "status": 42}, end

    # The same session as text, the stops without their pseudocode.
    stub = Stub(entry)
    text = debug(cli, "--connect", f"127.0.0.1:{stub.port}", "--binary", binary, "--no-pseudocode",
                 "--do", f"break {hex(entry)}; continue; mem 0x402000 2; continue; regs",
                 success=False, json_output=False)
    stub.join(10)
    lines = text.stdout.splitlines()
    assert lines[0] == ("connected: i386:x86-64, 4 registers, little-endian (binary), "
                        f"load bias {hex(BIAS)} (auxv)"), lines
    assert lines[1] == f"break {hex(entry)} <{function}>", lines
    assert lines[2] == (f"continue: stopped by SIGTRAP (breakpoint) at {hex(entry)} "
                        f"<{function}> thread 0x1"), lines
    assert lines[3] == "mem 0x402000: 0001", lines
    assert lines[4] == "continue: exited with status 42", lines
    # Nothing of an ended program is read: the operation fails, and the run with it.
    assert lines[5] == "regs: error: remote: the program has ended", lines

    # An address as the file links it, with an offset; the program resumed without waiting,
    # still running after a wait, then interrupted.
    stub = Stub(entry)
    text = debug(cli, "--connect", f"127.0.0.1:{stub.port}", "--binary", binary, "--load-address",
                 hex(0x400000 + BIAS), "--run-ms", "200", "--do",
                 f"break link:{hex(link_entry)}; clear link:0x400070+8; wmem 0x402010 01; go; regs; ",
                 success=False, json_output=False)
    stub.join(10)
    lines = text.stdout.splitlines()
    assert lines[0].endswith(f"load bias {hex(BIAS)} (given)"), lines
    assert lines[1:4] == [f"break {hex(entry)} <{function}>", f"clear {hex(entry)} <{function}>",
                          "wmem 0x402010"], lines
    assert lines[4] == "go: running", lines
    assert lines[5] == ("regs: error: remote: the program is running: wait for its stop or "
                        "interrupt it first"), lines
    stub = Stub(entry)
    report = debug(cli, "--json", "--connect", f"127.0.0.1:{stub.port}", "--run-ms", "200", "--do",
                   "wmem 0x402010 01; go; wait; interrupt; wmem 0x402010 00; go; wait")
    stub.join(10)
    _, went, waited, stopped, _, again, ended = report["operations"]
    assert went == {"op": "go", "running": True} and waited == {"op": "wait", "running": True}, report
    assert stopped["stop"] == {"kind": "stopped", "pc": hex(entry + 0x40), "signal": 2,
                               "signal_name": "SIGINT", "thread": "0x1"}, stopped
    assert again == {"op": "go", "running": True}, again
    assert ended["stop"] == {"kind": "exited", "status": 42}, ended

    # The file as a shared library of the process: listed once the program stands at its
    # entry, where --advance runs it.
    stub = Stub(entry)
    refused = debug(cli, "--connect", f"127.0.0.1:{stub.port}", "--binary", binary, "--module",
                    "tiny.elf", "--do", "state", success=False, json_output=False)
    stub.join(10)
    assert "--advance runs the program to its entry first" in refused.stderr, refused.stderr
    stub = Stub(entry)
    report = debug(cli, "--json", "--connect", f"127.0.0.1:{stub.port}", "--binary", binary,
                   "--module", "tiny.elf", "--advance", "--do", "state; libraries")
    stub.join(10)
    assert (report["load_bias"], report["load_bias_from"]) == (hex(BIAS), "module"), report
    assert report["operations"][0]["stop"]["symbol"] == function, report
    assert report["operations"][1]["libraries"] == [
        {"load_bias": "0x7f0000000000", "name": "/lib/ld.so"},
        {"load_bias": hex(BIAS), "name": "/opt/lib/tiny.elf"}], report
    assert in_order(stub.packets, [f"Z0,{entry:x},1", "vCont;c", f"z0,{entry:x},1"]), stub.packets

    # Without the program, a given byte order; failures name their cause.
    stub = Stub(entry)
    report = debug(cli, "--json", "--connect", f"127.0.0.1:{stub.port}", "--byte-order", "little",
                   "--do", "mem 0x500000 4; state", success=False)
    stub.join(10)
    assert (report["byte_order_from"], "load_bias" in report) == ("given", False), report
    assert len(report["operations"]) == 1 and "0x500000" in report["operations"][0]["error"], report
    stub = Stub(entry)
    report = debug(cli, "--json", "--connect", f"127.0.0.1:{stub.port}", "--do",
                   "features; frobnicate 1", success=False)
    stub.join(10)
    assert report["byte_order_from"] == "architecture", report
    assert report["operations"][0]["features"]["PacketSize"] == "1000", report
    assert "no operation frobnicate" in report["operations"][1]["error"], report

    closed = socket.socket()
    closed.bind(("127.0.0.1", 0))
    port = closed.getsockname()[1]
    closed.close()
    refused = debug(cli, "--connect", f"127.0.0.1:{port}", "--reply-ms", "500", "--do", "state",
                    success=False, json_output=False)
    assert "nothing listens" in refused.stderr, refused.stderr
    for arguments in (["--do", "state"], ["--connect", "127.0.0.1:1", "--do", "state", "--", "stub"]):
        refused = debug(cli, *arguments, success=False, json_output=False)
        assert "--connect, or as its command" in refused.stderr, refused.stderr

    # The stub as a command that speaks on its standard input and output. Its program ends
    # with the session unless the operations left it.
    command = ["--", sys.executable, __file__, "--stdio-stub", hex(entry)]
    if not POSIX:
        refused = debug(cli, "--do", "state", *command, success=False, json_output=False)
        assert "needs a POSIX host" in refused.stderr, refused.stderr
        return
    report = debug(cli, "--json", "--binary", binary, "--do", f"break {hex(entry)}; continue", *command)
    assert report["operations"][1]["stop"]["pseudocode"] == line, report
    assert report["at_end"] == "killed", report
    report = debug(cli, "--json", "--do", "state; detach", *command)
    assert "at_end" not in report and report["operations"][1] == {"op": "detach"}, report
    missing = debug(cli, "--do", "state", "--", "neverd-no-such-stub-command", success=False,
                    json_output=False)
    assert "does not start" in missing.stderr, missing.stderr


LIBRARY = r"""
volatile int counter = 7;
__attribute__((noinline)) int twice(int x) { return x * 2 + counter; }
__attribute__((noinline)) void keep(int v) { counter = v; }
"""

PROGRAM = r"""
#include <stdio.h>
int twice(int x);
void keep(int v);
int main(int argc, char **argv) {
  int v = twice(argc + 20);
  (void)argv;
  printf("value %d\n", v);
  keep(v);
  return v & 0x7f;
}
"""


def real_stub():
    for name in ("lldb-server", "gdbserver"):
        if shutil.which(name):
            return shutil.which(name)
    versioned = sorted(glob.glob("/usr/lib/llvm-*/bin/lldb-server"),
                       key=lambda path: int("".join(filter(str.isdigit, path)) or 0))
    return versioned[-1] if versioned else None


def launched(cli, directory):
    stub = real_stub()
    compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not sys.platform.startswith("linux") or not stub or not compiler:
        print("debug: no lldb-server or gdbserver with a C compiler here; the real stub is skipped")
        return
    lldb = "lldb-server" in Path(stub).name
    directory = Path(directory)
    (directory / "library.c").write_text(LIBRARY, encoding="utf-8")
    (directory / "program.c").write_text(PROGRAM, encoding="utf-8")
    # One program with the functions in it, one that takes them from a shared library.
    program, library, user = directory / "program", directory / "libtwice.so", directory / "user"
    build = [compiler, "-O1", "-g"]
    subprocess.run([*build, "-o", program, directory / "program.c", directory / "library.c"],
                   check=True, timeout=120)
    subprocess.run([*build, "-shared", "-fPIC", "-o", library, directory / "library.c"],
                   check=True, timeout=120)
    subprocess.run([*build, "-o", user, directory / "program.c", library, "-Wl,-rpath," + str(directory)],
                   check=True, timeout=120)

    def session(binary, run, operations, *options):
        # The stub as a command on its standard input and output.
        command = [stub, "gdbserver", "--fd", "0", "--", run, "one"] if lldb else [stub, "-", run, "one"]
        return subprocess.run([cli, "debug", "--json", "--binary", binary, *options, "--do", operations,
                               "--", *command], capture_output=True, encoding="utf-8", timeout=90)

    def listening(binary, run, operations):
        # The stub listening on a local port.
        probe = socket.socket()
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
        probe.close()
        command = ([stub, "gdbserver", f"127.0.0.1:{port}", "--", run, "one"] if lldb
                   else [stub, "--once", f"127.0.0.1:{port}", run, "one"])
        server = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            deadline = time.monotonic() + 20
            while True:
                result = subprocess.run(
                    [cli, "debug", "--json", "--connect", f"127.0.0.1:{port}", "--binary", binary,
                     "--do", operations], capture_output=True, encoding="utf-8", timeout=90)
                # The stub may not listen yet: nothing of the session has run then.
                if "nothing listens" not in result.stderr or time.monotonic() > deadline:
                    return result
                time.sleep(0.2)
        finally:
            server.kill()
            server.wait(10)

    result = listening(program, program, "break twice; continue; mem counter 4; step; continue")
    if result.returncode != 0 and not result.stdout:
        # A host that forbids tracing (a container without ptrace) starts no session.
        print(f"debug: the real stub started no session here: {result.stderr.strip()[:200]}")
        return
    report = json.loads(result.stdout)
    assert result.returncode == 0, (report, result.stderr)
    placed, hit, memory, step, end = report["operations"]
    assert placed["symbol"] == "twice", placed
    assert hit["stop"]["symbol"] == "twice" and hit["stop"]["pc"] == placed["address"], hit
    assert hit["stop"]["signal_name"] == "SIGTRAP", hit
    # The stop's line of pseudocode is the function's one statement.
    assert "return" in hit["stop"]["pseudocode"]["text"], hit
    assert memory["symbol"] == "counter", memory
    assert int.from_bytes(bytes.fromhex(memory["bytes"]), report["byte_order"]) == 7, memory
    # One instruction on, out of the breakpoint and still in the function.
    assert step["stop"]["symbol"].startswith("twice+0x"), step
    # twice(argc + 20) with one argument is 22 * 2 + 7.
    assert end["stop"]["kind"] == "exited" and end["stop"]["status"] == 51, end
    assert "value 51" in end["stop"].get("output", "value 51"), end

    # The same as a command, with a watchpoint where the host gives the stub hardware ones.
    result = session(program, program, "watch counter 4; continue")
    report = json.loads(result.stdout)
    placed, *rest = report["operations"]
    if "error" in placed:
        print(f"debug: the real stub sets no watchpoint here: {placed['error'][:200]}")
    else:
        assert result.returncode == 0, (report, result.stderr)
        stop = rest[0]["stop"]
        assert stop["reason"] == "watchpoint" or "watch_address" in stop, stop
        assert stop["symbol"].startswith("keep"), stop
        assert report["at_end"] == "killed", report

    # A function of the shared library, found once the program stands at its entry.
    result = session(library, user, "break twice; continue; continue", "--module", library.name,
                     "--advance")
    report = json.loads(result.stdout) if result.stdout else {}
    assert result.returncode == 0 and report.get("load_bias_from") == "module", (report, result.stderr)
    placed, hit, end = report["operations"]
    assert placed["symbol"] == "twice" and hit["stop"]["symbol"] == "twice", report
    assert hit["stop"]["pc"] == hex(int(placed["address"], 16)), report
    assert end["stop"] == {"kind": "exited", "status": 51} or end["stop"]["status"] == 51, end
    print(f"debug: checked against {stub}")


def main():
    if sys.argv[1] == "--stdio-stub":
        serve_stdio(int(sys.argv[2], 16))
        return
    cli = sys.argv[1]
    if len(sys.argv) > 2 and os.name == "nt":
        os.environ["PATH"] = str(Path(sys.argv[2]).parent) + os.pathsep + os.environ["PATH"]
    with tempfile.TemporaryDirectory(prefix="neverd-cli-debug-") as directory:
        served(cli, directory)
        launched(cli, directory)


if __name__ == "__main__":
    main()
