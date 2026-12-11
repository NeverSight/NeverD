#!/usr/bin/env python3
"""Generate inert cross-format inputs and measure Release Object Inspector."""
import argparse
import hashlib
import json
import os
import platform
from pathlib import Path
import re
import subprocess
import time

from worker_ipc_bench import distribution


def run(*command, **kwargs):
    return subprocess.run(
        [str(arg) for arg in command], check=True, text=True,
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kwargs
    )


def fixtures(root, clang, linker, symbol_count):
    root.mkdir(parents=True, exist_ok=True)
    code = root / "symbols.c"
    code.write_text(
        "".join(f"int fixture_symbol_{index} = {index};\n" for index in range(symbol_count))
        + "int entry(void) { return fixture_symbol_1; }\n",
        encoding="ascii",
    )
    paths = {}
    for kind, suffix, triple in (
        ("pe", ".exe", "x86_64-pc-windows-msvc"),
        ("elf", ".elf", "x86_64-unknown-linux-gnu"),
        ("macho", ".macho", "arm64-apple-macos12"),
    ):
        image = root / ("symbols" + suffix)
        obj = image.with_suffix(suffix + ".obj")
        run(clang, "-target", triple, "-ffreestanding", "-fno-asynchronous-unwind-tables",
            "-c", code, "-o", obj)
        if kind == "pe":
            run(linker / "lld-link", "/entry:entry", "/subsystem:console", "/nodefaultlib",
                "/debug:dwarf", "/opt:noref", "/timestamp:0", f"/out:{image}", obj)
        elif kind == "elf":
            run(linker / "ld.lld", "--build-id=none", "-e", "entry", "-o", image, obj)
        else:
            run(linker / "ld64.lld", "-arch", "arm64", "-platform_version", "macos", "12.0",
                "12.0", "-e", "_entry", "-no_uuid", "-o", image, obj)
        obj.unlink()
        paths[kind] = image
    return paths


def timed(*command, env=None):
    darwin = platform.system() == "Darwin"
    timer_flag = "-l" if darwin else "-v"
    start = time.perf_counter_ns()
    result = run("/usr/bin/time", timer_flag, *command, env=env)
    duration = (time.perf_counter_ns() - start) / 1e6
    pattern = (r"(\d+)\s+maximum resident set size" if darwin else
               r"Maximum resident set size \(kbytes\):\s+(\d+)")
    value = re.search(pattern, result.stderr)
    return result.stdout, duration, int(value[1]) * (1 if darwin else 1024)


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--neverd", required=True, type=Path)
    cli.add_argument("--qt-test", type=Path)
    cli.add_argument("--clang", default="clang")
    cli.add_argument("--linker-directory", required=True, type=Path)
    cli.add_argument("--corpus", required=True, type=Path)
    cli.add_argument("--output", required=True, type=Path)
    cli.add_argument("--revision", required=True)
    cli.add_argument("--symbol-count", type=int, default=24000)
    opts = cli.parse_args()
    if not 9022 <= opts.symbol_count <= 100000:
        cli.error("the harness requires 9022–100000 fixture symbols")
    if platform.system() not in ("Darwin", "Linux"):
        cli.error("peak RSS collection uses the Darwin or GNU time utility")
    paths = fixtures(opts.corpus.resolve(), opts.clang, opts.linker_directory,
                     opts.symbol_count)
    report = {
        "schema": 1, "revision": opts.revision, "platform": platform.platform(),
        "python": platform.python_version(), "symbol_count": opts.symbol_count,
        "compiler": run(opts.clang, "--version").stdout.splitlines()[0],
        "linker": run(opts.linker_directory / "ld.lld", "--version").stdout.strip(),
        "samples": {},
    }
    for kind, path in paths.items():
        sample = {"sha256": hashlib.sha256(path.read_bytes()).hexdigest(), "bytes": path.stat().st_size}
        _, elapsed, rss = timed(opts.neverd.resolve(), "headers", path)
        sample["legacy_cli_headers_ms"], sample["legacy_cli_peak_rss_bytes"] = elapsed, rss
        out, elapsed, rss = timed(opts.neverd.resolve(), "objdump", path, "--headers", "--json")
        sample["cli_first_page_ms"], sample["cli_peak_rss_bytes"] = elapsed, rss
        assert json.loads(out)["rows"]
        if opts.qt_test:
            env = dict(os.environ, QT_QPA_PLATFORM="offscreen", NEVERD_OBJECT_BENCH_INPUT=str(path))
            out, _, rss = timed(opts.qt_test.resolve(), "benchmark", env=env)
            measured = json.loads(re.search(r"OBJECT_BENCH (\{.*\})", out)[1])
            sample["qt_first_table_ms"] = measured["first_table_ms"]
            sample["qt_filter"] = distribution(measured["filter_ms"])
            sample["qt_process_tree_peak_rss_bytes"] = rss
        report["samples"][kind] = sample
    opts.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
