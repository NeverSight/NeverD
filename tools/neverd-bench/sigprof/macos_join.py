"""Measure the worker-return and native join boundaries of a marked macOS CLI."""

from pathlib import Path
import statistics
import struct
import subprocess


# The native library writes this fixed-width record into a fresh mapping.
PACKET = struct.Struct("=19Q")


def build_library(scratch, executable):
    source = Path(__file__).with_name("macos-join.c")
    arches = subprocess.check_output(["lipo", "-archs", executable], text=True).split()
    flags = [flag for arch in arches for flag in ("-arch", arch)]
    library = scratch / "join.dylib"
    subprocess.run(["xcrun", "clang", "-O2", "-Wall", "-Wextra", "-Werror", *flags,
                    "-dynamiclib", source, "-o", library], check=True)
    return library


def decode(packet, ms):
    (version, creates, joins, returned, terminating, join_start, joined,
     wait_count, wait_start, resumed, cpu_start, cpu_end, wait_ok,
     wake_count, state_start, blocked, wake_start, wake_end, wake_ok) = PACKET.unpack(packet)
    if version != 1:
        raise ValueError("join probe did not produce a supported record")
    if creates != 1 or joins != 1 or not joined:
        return {"status": "no_unique_join"}
    if not (0 < returned <= joined and 0 < join_start <= joined):
        raise ValueError("worker return or join outside the observed interval")
    result = {"status": "wake_unresolved", "return_to_join_ms": (joined - returned) * ms}
    if returned <= terminating <= joined:
        result["return_to_terminate_hook_ms"] = (terminating - returned) * ms
    if not (wait_count == wake_count == 1 and wait_ok and wake_ok and blocked):
        return result
    if not (returned <= terminating <= state_start and join_start <= wait_start <= state_start
            <= wake_start <= resumed <= joined and wake_start <= wake_end and cpu_start <= cpu_end):
        return result

    # The wake and the returning wait may overlap on different cores.
    # Lifetime of the wait brackets all initial-thread CPU in this interval.
    lower = max(0, resumed - wake_end) * ms
    upper = (resumed - wake_start) * ms
    cpu_upper = (cpu_end - cpu_start) / 1_000_000 + ms + 0.000001
    result.update(status="matched_wake",
                  return_to_wake_start_ms=(wake_start - returned) * ms,
                  wake_to_wait_return_ms=[lower, upper],
                  post_wake_off_cpu_lower_ms=max(0, lower - cpu_upper),
                  wait_return_to_join_ms=(joined - resumed) * ms)
    return result


def observe(run, library, record, clock, command, env, marked, errors, **options):
    if not marked:
        return run(clock, command, env, marked, errors, **options)
    record.write_bytes(bytes(PACKET.size))
    traced = {**env, "DYLD_INSERT_LIBRARIES": str(library), "NEVERD_BENCH_JOIN_RECORD": str(record)}
    row = run(clock, command, traced, marked, errors, **options)
    row["worker_join"] = decode(record.read_bytes(), clock.ms)
    return row


def summarize(records):
    joins = [row["worker_join"] for row in records]
    observed = [row for row in joins if "return_to_join_ms" in row]
    matched = [row for row in joins if row["status"] == "matched_wake"]
    result = {"launches": len(records), "observed_joins": len(observed), "matched_wakes": len(matched)}
    if observed:
        result["mean_return_to_join_ms"] = statistics.mean(row["return_to_join_ms"] for row in observed)
    if matched:
        result["matched_means_ms"] = {
            key: statistics.mean(row[key] for row in matched)
            for key in ("return_to_terminate_hook_ms", "return_to_wake_start_ms",
                        "post_wake_off_cpu_lower_ms", "wait_return_to_join_ms")
        }
        result["matched_means_ms"]["wake_to_wait_return_ms"] = [
            statistics.mean(row["wake_to_wait_return_ms"][i] for row in matched) for i in (0, 1)
        ]
    return result
