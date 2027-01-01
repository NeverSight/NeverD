#!/usr/bin/env python3
"""Check offline TCP replay from connection attempts through read readiness."""
import argparse
import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory

if __package__:
    from .test_android_dex_runtime import neverd_cli, run_android
else:
    from test_android_dex_runtime import neverd_cli, run_android


def check_prefix(before, after, operation, result):
    """Compare the full prefix. A None result must leave both call lists unchanged."""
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
                if result is not None:
                    event = dict(event, result=f"{result & ((1 << 64) - 1):x}")
            if new[index] != event:
                raise AssertionError(f"{name}[{index}]: expected {event}, got {new[index]}")
        if result is None and len(new) != len(old):
            raise AssertionError(f"{name} advanced past pending {operation}")
    if pending != [operation]:
        raise AssertionError(f"expected pending {operation}, got {pending}")


def exhausted(attempt, peer):
    return ("TCP connection failure contract exhausted after 1 supplied failures "
            f"(attempt {attempt} has no supplied result), peer_hex={peer['peer_hex']}")


def missing_peer(attempt, index, peer):
    return ("TCP peer has no matching offline connection attempt "
            f"(attempt {attempt}, connection index {index} has no supplied result), "
            f"peer_hex={peer['peer_hex']}")


def insufficient_send(offset, requested, remaining, index):
    return ("outgoing TCP stream exceeds its offline contract at "
            f"stream offset {offset} (request size {requested}, size after max_send 2, "
            f"bytes remaining {remaining}, connection index {index})")


def replay(cli, fixture, backend, directory):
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
    tls_read = {"register": "tpidr_el0", "offset": 16, "size": 4}

    def check_returns(options, original, returns):
        # The import thunk executes RET immediately after SVC. Observe X0
        # and errno before the caller resumes, including PCs of pending calls
        # that must not reach RET. Reconnect can replace errno, so only the
        # address and shape of the final TLS read are common to all returns.
        names = {name for name, _, _ in returns}
        calls = [call for call in original["android"]["native_calls"] if call["name"] in names]
        if len(calls) != len(returns):
            raise AssertionError(f"{fixture.name}: expected {len(returns)} calls, got {len(calls)}")
        tls = original["android"]["memory"][1]
        pcs = set()
        expected = []
        for call, (name, value, error) in zip(calls, returns):
            result = None if value is None else f"{value & ((1 << 64) - 1):x}"
            if (call["name"], call["result"]) != (name, result):
                raise AssertionError(f"{fixture.name}: expected {name} result {result}, got {call}")
            pc = int(call["pc"], 16) + 4
            pcs.add(pc)
            if value is not None:
                memory = [dict(tls, bytes_hex=struct.pack("<I", error).hex())]
                expected.append((pc, result, memory))
        options["android"]["observe_execution"] = {
            "pcs": sorted(pcs), "limit": max(1, len(expected)),
            "read_register_memory": [tls_read],
        }
        request.write_text(json.dumps(options), encoding="utf-8")
        watched = run_android(cli, fixture, request, report, original["stop_reason"])
        android = watched["android"]
        records = android.pop("execution_observations")
        # Only the main thread runs. Check order separately: both polls
        # can return zero at the same PC with the same errno.
        if (any(r["thread_id"] != 1000 for r in records)
                or any(a["instructions"] >= b["instructions"] for a, b in zip(records, records[1:]))):
            raise AssertionError(f"{fixture.name}: expected ordered returns on one thread")
        actual = [(int(r["pc"], 16), r["registers"][0], r["memory"]) for r in records]
        if android.pop("execution_observations_truncated") or actual != expected:
            raise AssertionError(f"{fixture.name}: expected returns {expected}, got {actual}")
        if watched != original:
            raise AssertionError(f"{fixture.name}: observing {returns} changed the replay")

    def run(entry, mode, network, words, diagnostic, *, errno, returned, clock=None, returns=()):
        options = {
            "backend": backend, "linux_files": {"files": []},
            "linux_network": network,
            "android": {
                "entry_symbol": entry, "arguments": [buffer, mode],
                "initialize": False, "libraries": {"libc.so": ["connect"]},
                "memory": [{"address": buffer, "size": 4096, "bytes_hex": "a5" * size}],
                "read_memory": [{"address": buffer, "size": size}],
                "read_register_memory": [tls_read],
                "observe_memory_on_failure": True,
            },
        }
        if clock is not None:
            options["linux_time"] = clock
        request.write_text(json.dumps(options), encoding="utf-8")
        stop = ("unsupported_service", None) if diagnostic else ("returned", f"{returned:x}")
        data = run_android(cli, fixture, request, report, stop[0])
        if (data["stop_reason"], data["return_value"]) != stop or diagnostic != data["diagnostic"]:
            raise AssertionError(f"{fixture.name}: {entry}({mode}): expected {stop} {diagnostic}, "
                                 f"got {data['stop_reason']} {data['return_value']} {data['diagnostic']}")
        expected = struct.pack(f"<{len(words)}q", *words).ljust(size, b"\xa5")
        output, tls = data["android"]["memory"]
        actual = bytes.fromhex(output["bytes_hex"])
        if actual != expected:
            raise AssertionError(f"{fixture.name}: expected {expected.hex()}, got {actual.hex()}")
        if bytes.fromhex(tls["bytes_hex"]) != struct.pack("<I", errno):
            raise AssertionError(f"{fixture.name}: {entry}({mode}): expected errno {errno}, got {tls}")
        if returns:
            check_returns(options, data, returns)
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
    failures(2, False, [0], "TCP peer has no matching offline connection attempt "
             "(attempt 2, connection index 1 has a different peer), "
             "peer_hex=0200232a7f0000010000000000000000")
    words = [0, -1, 13]
    before = failures(1, False, words, exhausted(3, peers[1]))
    # dlsym and libc syscall publish -1 and errno. Raw SVC preserves the
    # caller's seed (73) and returns the negative kernel error itself.
    for entries, operation, result, error, diagnostic in (
        (2, "connect", -1, 110, missing_peer(4, 2, peers[2])),
        (3, "syscall", -1, 113, missing_peer(5, 3, peers[3])),
        (4, 203, -4, 73, ""),
    ):
        words.extend([result, error])
        after = failures(entries, True, words, diagnostic)
        check_prefix(before, after, operation, result)
        before = after

    def stream(mode, connections, diagnostic, *, returns=()):
        network = {
            "connections": connections,
            "tcp_connect_failures": {"errno": 111, "count": 1, "after_connections": 0},
        }
        # Both successful connects reuse the refused FD. The fixture records
        # that reuse only after the second success and returns 5 after sending.
        words = [1, 1] if len(connections) == 2 else []
        return run("network_stream_identity", mode, network, words, diagnostic,
                   errno=111, returned=5, returns=returns)

    for mode in range(4):
        # A dup keeps the first stream alive when its FD is recycled. Even
        # with identical peers, bytes supplied to the other stream cannot help.
        selected = mode // 2
        connections = [dict(peers[0]), dict(peers[0])]
        connections[1 - selected]["expected_send_hex"] = "00ff"
        retry = stream(mode, [], exhausted(2, peers[0]))
        missing = missing_peer(3, 1, peers[0])
        reuse = stream(mode, connections[:1], missing,
                       returns=[("connect", -1, 111), ("connect", 0, 111), ("connect", None, 111)])
        check_prefix(retry, reuse, "connect", 0)

        pending = stream(mode, connections, insufficient_send(0, 2, 0, selected))
        check_prefix(reuse, pending, "connect", 0)
        connections[selected]["expected_send_hex"] = "00ff"
        sent = stream(mode, connections, "")
        check_prefix(pending, sent, "syscall" if mode & 1 else "send", 2)

    def send_poll(mode, expected, words, diagnostic="", *, retry=None, errno=73, **schedule):
        connection = dict(peers[0], max_send=2, expected_send_hex=expected, **schedule)
        connections = [connection]
        if retry is not None:
            connections.append(dict(peers[0], **retry))
        clock = {"advance_on_idle": True,
                 "clocks": [{"id": 1, "seconds": 10, "nanoseconds": 999_500_000}]}
        # The first connect precedes the errno seed. The next three results
        # are the send, write and poll. Watch the pending import as well.
        returns = [("connect", 0, 0)]
        names = ("syscall" if mode else "sendto", "write", "poll")
        returns.extend((name, value, 73) for name, value in zip(names, [*words, None]))
        if len(words) >= 3 and words[2] == 0:
            # Timeout reuses the FD and either the connect or syscall thunk.
            result = None if retry is None else words[6]
            returns.append(("syscall" if mode else "connect", result, errno))
            if result == 0:
                returns.append(("poll", words[8] if len(words) > 8 else None, errno))
        return run("network_send_poll", mode, {"connections": connections}, words, diagnostic,
                   errno=errno, returned=0, clock=clock, returns=returns)

    for mode in (0, 1):
        # The first send is capped at two bytes. write on a duplicate must
        # start there, not at the four bytes requested or a new FD cursor.
        first = send_poll(mode, "00", [], insufficient_send(0, 4, 1, 0))
        second = send_poll(mode, "00ff", [2], insufficient_send(2, 2, 0, 0))
        check_prefix(first, second, "syscall" if mode else "sendto", 2)
        wrong = send_poll(mode, "00ff4214", [2],
                          "outgoing TCP bytes differ from the offline contract at stream offset 3 "
                          "(buffer offset 1): expected 0x14, actual 0x13 (connection index 0)")
        check_prefix(second, wrong, "write", None)
        sent = "00ff4213"
        missing = ("socket readiness has no offline observation "
                   "(TCP connection index 0, read readiness), sent bytes 4")
        waiting = send_poll(mode, sent, [2, 2], missing)
        check_prefix(second, waiting, "write", 2)

        # A send does not imply a response. Silence must cover the entire
        # wait, and data arriving exactly at the deadline wins over timeout.
        short = send_poll(mode, sent, [2, 2], missing + ", receive quiet through 999999 ns elapsed",
                          receive_quiet_after_connect_ns=999_999)
        check_prefix(waiting, short, "poll", None)
        timeout_words = [2, 2, 0, 0, 11, 500_000]
        quiet = {"receive_quiet_after_connect_ns": 1_000_000}
        timeout = send_poll(mode, sent, timeout_words, missing_peer(2, 1, peers[0]), **quiet)
        check_prefix(short, timeout, "poll", 0)
        event = {"after_send": 4, "ready_at_ns": 1_000_000, "receive_hex": "5a"}
        ready = send_poll(mode, sent, [2, 2, 1, 1, 11, 500_000, 0x5a], receive_events=[event])
        check_prefix(waiting, ready, "poll", 1)

        # Both descriptors are closed on timeout. The same peer and FD at
        # the same virtual instant must not inherit the old quiet interval.
        operation = "syscall" if mode else "connect"
        failed = send_poll(mode, sent, timeout_words + [-1, 101], retry={"connect_errno": 101},
                           errno=101, **quiet)
        check_prefix(timeout, failed, operation, -1)
        fresh = send_poll(mode, sent, timeout_words + [0, 73],
                          "socket readiness has no offline observation "
                          "(TCP connection index 1, read readiness)", retry={}, **quiet)
        check_prefix(timeout, fresh, operation, 0)
        immediate = send_poll(mode, sent, timeout_words + [0, 73, 0],
                              retry={"receive_quiet_after_connect_ns": 0}, **quiet)
        check_prefix(fresh, immediate, "poll", 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--backend", default="unicorn", choices=("unicorn", "hvf", "kvm", "whp"))
    args = parser.parse_args()
    cli = neverd_cli(args.build)
    fixtures = args.build / "unittests" / "emulation" / "android-fixtures"
    with TemporaryDirectory() as temp:
        for optimization in ("O0", "O2"):
            for packing in ("none", "android", "relr"):
                fixture = fixtures / f"network-{optimization}-{packing}.so"
                replay(cli, fixture, args.backend, Path(temp))
                print(f"{args.backend}: {fixture.name} passed")


if __name__ == "__main__":
    main()
