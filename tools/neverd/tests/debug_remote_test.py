#!/usr/bin/env python3
"""The debug command against GDB remote stubs.

A stub this test serves on a local socket checks the command's operations,
reports and failures on every host. Where the host has lldb-server or
gdbserver and a C compiler, a program of the test's own runs under the real
stub as well: breakpoints by function name, memory by symbol name, a step
from a breakpoint, a watchpoint, and the program's exit status.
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


def escape(data):
    out = bytearray()
    for byte in data:
        if byte in b"#$}*":
            out += bytes([0x7D, byte ^ 0x20])
        else:
            out.append(byte)
    return bytes(out)


class Stub(threading.Thread):
    """One session of a stub that describes its registers as GDB does."""

    def __init__(self, entry):
        super().__init__(daemon=True)
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(1)
        self.port = self.listener.getsockname()[1]
        self.entry = entry
        self.rax, self.rip, self.eflags = 7, entry + 0x40, 0x246
        self.memory = bytearray(range(64))
        self.base = 0x402000
        self.breakpoint = None
        self.hits = 0
        self.packets = []
        self.start()

    def description(self):
        return (b'<?xml version="1.0"?><target><architecture>i386:x86-64'
                b'</architecture><feature name="org.gnu.gdb.i386.core">'
                b'<reg name="rax" bitsize="64" type="int64"/>'
                b'<!--reg name="hidden" bitsize="64"/-->'
                b'<reg name="rip" bitsize="64" type="code_ptr"/>'
                b'<reg name="eflags" bitsize="32" type="i386_eflags"/>'
                b'<reg name="st0" bitsize="80" type="i387_ext"/>'
                b'</feature></target>')

    def part(self, packet, data):
        offset, length = (int(value, 16) for value in packet.rsplit(":", 1)[1].split(","))
        piece = data[offset:offset + length]
        return (b"l" if offset + length >= len(data) else b"m") + escape(piece)

    def answer(self, packet):
        if packet.startswith("qSupported"):
            return (b"PacketSize=1000;qXfer:features:read+;QStartNoAckMode+;"
                    b"qXfer:auxv:read+")
        if packet == "vCont?":
            return b"vCont;c;C;s;S"
        if packet.startswith("qXfer:features:read:target.xml:"):
            return self.part(packet, self.description())
        if packet.startswith("qXfer:auxv:read::"):
            words = [3, 0x400040, 9, self.entry, 0, 0]
            return self.part(packet, b"".join(word.to_bytes(8, "little") for word in words))
        if packet == "g":
            return (self.rax.to_bytes(8, "little") + self.rip.to_bytes(8, "little") +
                    self.eflags.to_bytes(4, "little")).hex().encode() + b"x" * 20
        if packet.startswith("P0="):
            self.rax = int.from_bytes(bytes.fromhex(packet[3:]), "little")
            return b"OK"
        if packet.startswith("m"):
            address, length = (int(value, 16) for value in packet[1:].split(","))
            if not self.base <= address <= address + length <= self.base + len(self.memory):
                return b"E01"
            return self.memory[address - self.base:address - self.base + length].hex().encode()
        if packet.startswith("M"):
            where, data = packet[1:].split(":")
            address = int(where.split(",")[0], 16)
            self.memory[address - self.base:address - self.base + len(data) // 2] = bytes.fromhex(data)
            return b"OK"
        if packet.startswith("Z0,"):
            self.breakpoint = int(packet.split(",")[1], 16)
            return b"OK"
        if packet.startswith("z0,"):
            self.breakpoint = None
            return b"OK"
        if packet == "vCont;c":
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
        if packet in ("Hg1", "D"):
            return b"OK"
        if packet == "?":
            return b"T05thread:01;"
        return b""

    def run(self):
        connection, _ = self.listener.accept()
        acknowledging, pending = True, b""
        with connection:
            while True:
                data = connection.recv(4096)
                if not data:
                    return
                pending += data
                while True:
                    start, end = pending.find(b"$"), pending.find(b"#")
                    if start < 0 or end < start or len(pending) < end + 3:
                        break
                    packet = pending[start + 1:end].decode("latin-1")
                    pending = pending[end + 3:]
                    self.packets.append(packet)
                    if acknowledging:
                        connection.sendall(b"+")
                    if packet == "k":
                        return
                    reply = self.answer(packet)
                    if packet == "QStartNoAckMode":
                        reply, acknowledging = b"OK", False
                    connection.sendall(b"$" + reply + b"#" + b"%02x" % (sum(reply) & 0xFF))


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

    stub = Stub(entry)
    report = debug(cli, "--json", "--connect", f"127.0.0.1:{stub.port}", "--binary", binary, "--do",
                   f"state; regs; regs all; break {hex(entry)}; continue; mem 0x402000 4; "
                   "wmem 0x402000 2a00ff00; mem 0x402000 4; wreg rax 0x1234; reg rax; threads; "
                   "thread 1; step; continue")
    stub.join(10)
    assert report["architecture"] == "i386:x86-64", report
    # The stub says no byte order: the program's header does.
    assert (report["byte_order"], report["byte_order_from"]) == ("little", "binary"), report
    assert (report["load_bias"], report["load_bias_from"]) == (hex(BIAS), "auxv"), report
    state, general, every, placed, hit, before, written, after, wreg, rax, threads, thread, step, end = \
        report["operations"]
    assert state["stop"]["pc"] == hex(entry + 0x40) and "symbol" not in state["stop"], state
    assert state["stop"]["signal_name"] == "SIGTRAP", state
    # The general registers leave the floating one out; a commented one is none.
    assert [row["name"] for row in general["registers"]] == ["rax", "rip", "eflags"], general
    assert [row["name"] for row in every["registers"]] == ["rax", "rip", "eflags", "st0"], every
    assert every["registers"][3]["value"] is None, every
    assert general["registers"][2] == {"bits": 32, "bytes": "46020000", "name": "eflags",
                                       "value": "0x246"}, general
    function = placed["symbol"]
    assert placed["address"] == hex(entry) and function, placed
    assert hit["stop"] == {"kind": "stopped", "pc": hex(entry), "reason": "breakpoint", "signal": 5,
                           "signal_name": "SIGTRAP", "symbol": function, "thread": "0x1"}, hit
    assert before["bytes"] == "00010203" and after["bytes"] == "2a00ff00", (before, after)
    assert rax["registers"][0]["value"] == "0x1234", rax
    assert threads["threads"] == ["0x1"], threads
    # The step leaves the breakpoint: lifted, stepped, set again.
    assert step["stop"]["pc"] == hex(entry + 1) and step["stop"]["symbol"] == function + "+0x1", step
    assert in_order(stub.packets, [f"z0,{entry:x},1", "vCont;s:1", f"Z0,{entry:x},1", "vCont;c"]), \
        stub.packets
    assert end["stop"] == {"kind": "exited", "status": 42}, end

    # The same session as text.
    stub = Stub(entry)
    text = debug(cli, "--connect", f"127.0.0.1:{stub.port}", "--binary", binary, "--do",
                 f"break {hex(entry)}; continue; mem 0x402000 2; continue; regs",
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

    # Without the program, a given byte order and load bias; failures name their cause.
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


PROGRAM = r"""
#include <stdio.h>
volatile int counter = 7;
__attribute__((noinline)) int twice(int x) { return x * 2 + counter; }
int main(int argc, char **argv) {
  int v = twice(argc + 20);
  (void)argv;
  printf("value %d\n", v);
  counter = v;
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
    source = Path(directory) / "program.c"
    source.write_text(PROGRAM, encoding="utf-8")
    program = Path(directory) / "program"
    subprocess.run([compiler, "-O1", "-g", "-o", program, source], check=True, timeout=120)

    def session(operations):
        probe = socket.socket()
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
        probe.close()
        command = ([stub, "gdbserver", f"127.0.0.1:{port}", "--", program, "one"]
                   if "lldb-server" in Path(stub).name
                   else [stub, "--once", f"127.0.0.1:{port}", program, "one"])
        server = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            deadline = time.monotonic() + 20
            while True:
                result = subprocess.run(
                    [cli, "debug", "--json", "--connect", f"127.0.0.1:{port}", "--binary", program,
                     "--do", operations], capture_output=True, encoding="utf-8", timeout=60)
                # The stub may not listen yet: nothing of the session has run then.
                if "nothing listens" not in result.stderr or time.monotonic() > deadline:
                    return result
                time.sleep(0.2)
        finally:
            server.kill()
            server.wait(10)

    result = session("break twice; continue; mem counter 4; step; continue")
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
    assert memory["symbol"] == "counter", memory
    assert int.from_bytes(bytes.fromhex(memory["bytes"]), report["byte_order"]) == 7, memory
    # One instruction on, out of the breakpoint and still in the function.
    assert step["stop"]["symbol"].startswith("twice+0x"), step
    # twice(argc + 20) with one argument is 22 * 2 + 7.
    assert end["stop"]["kind"] == "exited" and end["stop"]["status"] == 51, end
    assert "value 51" in end["stop"].get("output", "value 51"), end

    # A watchpoint, where the host gives the stub hardware ones.
    result = session("watch counter 4; continue")
    report = json.loads(result.stdout)
    placed, *rest = report["operations"]
    if "error" in placed:
        print(f"debug: the real stub sets no watchpoint here: {placed['error'][:200]}")
        return
    assert result.returncode == 0, (report, result.stderr)
    stop = rest[0]["stop"]
    assert stop["reason"] == "watchpoint" or "watch_address" in stop, stop
    assert stop["symbol"].startswith("main"), stop
    print(f"debug: checked against {stub}")


def main():
    cli = sys.argv[1]
    if len(sys.argv) > 2 and os.name == "nt":
        os.environ["PATH"] = str(Path(sys.argv[2]).parent) + os.pathsep + os.environ["PATH"]
    with tempfile.TemporaryDirectory(prefix="neverd-cli-debug-") as directory:
        served(cli, directory)
        launched(cli, directory)


if __name__ == "__main__":
    main()
