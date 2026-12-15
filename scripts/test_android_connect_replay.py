#!/usr/bin/env python3
"""Check that extending an offline TCP input completes only its pending call."""
import argparse
import json
from pathlib import Path
import struct
import subprocess
from tempfile import TemporaryDirectory


def check_prefix(before, after, operation, result):
    """Compare every field, including the arguments and site of the pending call."""
    pending = []
    for name, old, new in (
        ("native", before["android"]["native_calls"], after["android"]["native_calls"]),
        ("raw", before["services"], after["services"]),
    ):
        if len(new) < len(old):
            raise AssertionError(f"{name} prefix shortened")
        for index, event in enumerate(old):
            if event["result"] is None:
                pending.append(event["name"] if name == "native" else int(event["number"], 16))
                event = dict(event, result=f"{result & ((1 << 64) - 1):x}")
            if new[index] != event:
                raise AssertionError(f"{name}[{index}]: expected {event}, got {new[index]}")
    if pending != [operation]:
        raise AssertionError(f"expected pending {operation}, got {pending}")


def replay(probe, fixture, backend, directory):
    # network_connect_failures opens loopback sockets on ports 9001 through
    # 9003. The counted error occupies the second attempt, not a peer slot.
    peers = [
        {"peer_hex": "020023297f0000010000000000000000"},
        {"peer_hex": "0a00232a000000000000000000000000000000000000000100000000", "connect_errno": 110},
        {"peer_hex": "0200232b7f0000010000000000000000", "connect_errno": 113},
        {"peer_hex": "0a00232b000000000000000000000000000000000000000100000000", "connect_errno": 4},
    ]
    request = directory / "options.json"
    report = directory / "report.json"
    buffer = 0x20000000
    size = 9 * 8

    def run(entry, mode, network, words, diagnostic, *, errno, returned):
        options = {
            "backend": backend, "linux_files": {"files": []},
            "linux_network": network,
            "android": {
                "entry_symbol": entry, "arguments": [buffer, mode],
                "initialize": False, "libraries": {"libc.so": ["connect"]},
                "memory": [{"address": buffer, "size": 4096, "bytes_hex": "a5" * size}],
                "read_memory": [{"address": buffer, "size": size}],
                "read_register_memory": [{"register": "tpidr_el0", "offset": 16, "size": 4}],
                "observe_memory_on_failure": True,
            },
        }
        request.write_text(json.dumps(options), encoding="utf-8")
        proc = subprocess.run([probe, fixture, "android-aarch64-api28-v1", request, report],
                              stderr=subprocess.PIPE, text=True)
        if proc.returncode:
            raise RuntimeError(f"{fixture.name}: probe exited {proc.returncode}: {proc.stderr}")
        data = json.loads(report.read_bytes())
        stop = ("unsupported_service", None) if diagnostic else ("returned", f"{returned:x}")
        if (data["stop_reason"], data["return_value"]) != stop or diagnostic not in data["diagnostic"]:
            raise AssertionError(f"{fixture.name}: {entry}({mode}): expected {stop} {diagnostic}, "
                                 f"got {data['stop_reason']} {data['return_value']} {data['diagnostic']}")
        expected = struct.pack(f"<{len(words)}q", *words).ljust(size, b"\xa5")
        output, tls = data["android"]["memory"]
        actual = bytes.fromhex(output["bytes_hex"])
        if actual != expected:
            raise AssertionError(f"{fixture.name}: expected {expected.hex()}, got {actual.hex()}")
        if bytes.fromhex(tls["bytes_hex"]) != struct.pack("<I", errno):
            raise AssertionError(f"{fixture.name}: {entry}({mode}): expected errno {errno}, got {tls}")
        return data

    def failures(entries, fixed, words, diagnostic):
        counted = {"errno": 13, "count": 1}
        if fixed:
            counted["after_connections"] = 1
        network = {"connections": peers[:entries], "tcp_connect_failures": counted}
        # The caller seeds errno before each pending call. The final raw SVC preserves it.
        return run("network_connect_failures", 0, network, words, diagnostic, errno=73, returned=0)

    # Appending without fixing the count's position moves it behind the new
    # exact peer. The guest must then stop *earlier*, not consume that error.
    failures(2, False, [0], "attempt 2, connection index 1 has a different peer")
    words = [0, -1, 13]
    before = failures(1, False, words, "attempt 3 has no supplied result")
    # dlsym and libc syscall publish -1 and errno. Raw SVC preserves the
    # caller's seed (73) and returns the negative kernel error itself.
    for entries, operation, result, error, diagnostic in (
        (2, "connect", -1, 110, "attempt 4, connection index 2 has no supplied result"),
        (3, "syscall", -1, 113, "attempt 5, connection index 3 has no supplied result"),
        (4, 203, -4, 73, ""),
    ):
        words.extend([result, error])
        after = failures(entries, True, words, diagnostic)
        check_prefix(before, after, operation, result)
        before = after

    def stream(mode, connections, diagnostic):
        network = {
            "connections": connections,
            "tcp_connect_failures": {"errno": 111, "count": 1, "after_connections": 0},
        }
        # Both successful connects reuse the refused FD. The fixture records
        # that reuse only after the second success and returns 5 after sending.
        words = [1, 1] if len(connections) == 2 else []
        return run("network_stream_identity", mode, network, words, diagnostic, errno=111, returned=5)

    for mode in range(4):
        # A dup keeps the first stream alive when its FD is recycled. Even
        # with identical peers, bytes supplied to the other stream cannot help.
        selected = mode // 2
        connections = [dict(peers[0]), dict(peers[0])]
        connections[1 - selected]["expected_send_hex"] = "00ff"
        retry = stream(mode, [], "attempt 2 has no supplied result")
        reuse = stream(mode, connections[:1], "attempt 3, connection index 1 has no supplied result")
        check_prefix(retry, reuse, "connect", 0)
        pending = stream(mode, connections,
                         "stream offset 0 (request size 2, size after max_send 2, "
                         f"bytes remaining 0, connection index {selected})")
        check_prefix(reuse, pending, "connect", 0)
        connections[selected]["expected_send_hex"] = "00ff"
        sent = stream(mode, connections, "")
        check_prefix(pending, sent, "syscall" if mode & 1 else "send", 2)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--backend", default="unicorn", choices=("unicorn", "hvf", "kvm", "whp"))
    args = parser.parse_args()
    probe = args.build / "bin" / "neverd-process-probe"
    fixtures = args.build / "unittests" / "emulation" / "android-fixtures"
    with TemporaryDirectory() as temp:
        for optimization in ("O0", "O2"):
            for packing in ("none", "android", "relr"):
                fixture = fixtures / f"network-{optimization}-{packing}.so"
                replay(probe, fixture, args.backend, Path(temp))
                print(f"{args.backend}: {fixture.name} passed")


if __name__ == "__main__":
    main()
