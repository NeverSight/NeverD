"""Verify C and machine behavior from inputs and outputs only; never edit them."""

from functools import partial
import json
from pathlib import Path
import re
import subprocess
import sys

from elftools.elf.elffile import ELFFile

import contract as k
import fast_text_check as fast
import machine
from machine import require
import probes
import records
import scalars

PROBE = """#include <stdint.h>
typedef uint64_t word_t;
uint64_t sink(uint64_t fn, const uint64_t args[16]);
#define CALLN_(addr,...) sink((addr),(uint64_t[16]){__VA_ARGS__})
#define CALLP_(fn,...) sink((uint64_t)(fn),(uint64_t[16]){__VA_ARGS__})
void check(uint8_t *p, uint8_t *other, uint8_t *local_70, uint64_t k) {
    uint64_t fn = 7, r9 = 0, r15 = 0;
    uint8_t slot = 0;
"""


def typecheck(cc, label, text, *, invalid_float=False):
    proc = subprocess.run(
        [
            cc,
            *machine.flags("x86_64"),
            *machine.STRICT,
            "-fsyntax-only",
            "-x",
            "c",
            "-",
        ],
        input=text,
        timeout=20,
        capture_output=True,
        text=True,
    )
    error = next((s for s in proc.stderr.splitlines() if "error:" in s), "")
    if invalid_float:
        require(
            proc.returncode == 1 and "double" in error and "uint8_t *" in error,
            label
            + ": pointer-to-double must remain a type error; do not cast via integer.",
        )
        return
    if proc.returncode:
        line = re.match(r"^<stdin>:(\d+):", error)
        example = text.splitlines()[int(line[1]) - 1].strip() if line else ""
        raise machine.Rejected(f"types {label}: {error[:240]} In: {example[:180]}")


def copy_checks(cc, results):
    tests = probes.BOUNDARY + probes.COPIES
    require(
        len(results["copies"]) == len(tests)
        and len(results["snippets"]) == len(probes.SNIPPETS),
        "Missing type evidence.",
    )
    count = 0
    for (label, body, pointers, words), actual in zip(
        tests, results["copies"], strict=True
    ):
        if count < len(probes.BOUNDARY):
            require(
                actual == body,
                f"types {label}: no integer destination evidence. "
                f"Expected unchanged {body!r}; got {actual!r}. Never infer types from names.",
            )
        else:
            probes.same_copies([body, pointers, words], actual, fast)
            typecheck(cc, label, PROBE + actual + "\n}\n")
        count += 1
    for (label, _, want), row in zip(probes.SNIPPETS, results["snippets"], strict=True):
        typecheck(cc, label, row["text"], invalid_float=bool(want))
        require(row["status"] == want, f"types {label}: expected Fast exit {want}.")
        count += 1
    return count


def slot_checks(cc, results):
    count = 0
    for example, actual in zip(probes.slots(fast), results["slots"], strict=True):
        label, body, machine_, takes, regs = example
        expected = fast.place_arguments(body, set(takes), machine_, regs)
        probes.same_calls(expected, actual, fast)
        require(
            "uint32_t" not in actual, "ABI " + label + ": preserve full 64-bit values."
        )
        typecheck(cc, "ABI " + label, PROBE + "    (void)" + actual + ";\n}\n")
        count += 1
    return count


def listing_checks(image, full, single, entries, *, real_only=False):
    """Check both listings and, in the generated suites, damaged transfers."""
    # The requested --func is the link entry, not necessarily the first
    # function in address order.
    with image.open("rb") as stream:
        entry = ELFFile(stream)["e_entry"]
    require(entry in entries, "ELF entry is not a covered function.")
    markers = list(re.finditer(r"^// 0x[0-9A-Fa-f]+$", full, re.M))
    n = len(entries)
    require(
        len(markers) == n >= (1 if real_only else 3) and full.rstrip().endswith("}"),
        "Incomplete Fast source.",
    )
    if real_only:
        functions = fast.parse(full)
        selected = fast.parse(single)
        require(
            f"{n} functions, 0 left out;" in full
            and sorted(f.addr for f in functions) == entries
            and [f.addr for f in selected] == [entry],
            "Incomplete source listing or selection.",
        )
        if n == 1:
            require(
                full[markers[0].start() :].rstrip() == single.strip(),
                "Full and selected scalar listings differ.",
            )
        # Check --func against the actual callees. In isolation it has no
        # prototype evidence and an empty call could look valid.
        short = fast.argument_check(
            [selected[0] if f.addr == entry else f for f in functions]
        )
        require(not short, f"Selected function lost arguments: {short[:2]}")
        return 2
    last = markers[-1].start()
    opening = full.index("\n{", last)
    end = full.index("\n}\n")
    omitted = full.replace(
        f"{n} functions, 0 left out;", f"{n + 1} functions, 1 left out;", 1
    )
    nested = "// 0xCafe\nuint64_t f(uint64_t x)\n{\n    if (x) {\n        return x;\n    }\n    return 7;\n}\n"
    require(omitted != full, "Need a complete Fast listing with no omissions.")
    count = 0
    for text, expected in [
        (full, entries),
        (single, [entry]),
        (omitted, entries),
        (nested, [0xCAFE]),
        (full.rstrip()[:-1], []),
        (full[:end] + full[end + 2 :], []),
        (full[:opening] + "\n", []),
        (full[:last], []),
        (full[:last] + markers[-2].group() + full[markers[-1].end() :], []),
        (full[: opening - 1] + full[opening:], []),
    ]:
        require(
            sorted(f.addr for f in fast.parse(text)) == expected,
            "Invalid listing accepted or valid functions lost.",
        )
        count += 1
    return count


def accept(source, out, job, tools, *, replay=False):
    results = k.load(out / "results.json")
    tags = [d["id"] for d in job["images"]]
    require(
        tags
        and len(tags) == len(set(tags))
        and set(results["images"]) == set(tags)
        and {p.name for p in out.iterdir()}
        == {"results.json", *(t + ".c" for t in tags)},
        "Missing, duplicate or extra output.",
    )
    checks = dict(types=0, listings=0, functions=0, machine=0)
    profile = job.get("profile")
    series = profile is None and job.get("series") is True
    require(not replay or series or profile == "kernels", "Unexpected replay suite.")
    compare = {
        None: partial(machine.compare, replay=replay),
        "records": records.compare,
        "scalars": scalars.compare,
        "kernels": scalars.compare,
    }[profile]
    if profile == "records":
        checks["calls"] = 0
    elif profile is None and job["item"] == "word-copies":
        checks["types"] += copy_checks(tools["cc"], results)
    evidence = []
    for d in job["images"]:
        if profile == "kernels" and d.get("replay_only", False) != replay:
            continue
        tag = d["id"]
        image = source / (tag + ".elf")
        require(k.digest(image.read_bytes()) == d["elf_sha256"], "ELF digest changed.")
        entries = d["entries"]
        checks["listings"] += listing_checks(
            image,
            (source / (tag + ".fast.c")).read_text(),
            (source / (tag + ".single.c")).read_text(),
            entries,
            real_only=profile is not None,
        )
        text = (out / (tag + ".c")).read_text()
        row = results["images"][tag]
        require(k.digest(text.encode()) == row["sha256"], "Generated C digest changed.")
        generated = re.findall(r"^uint64_t def_([0-9a-f]+)\(", text, re.M)
        require(
            sorted(int(s, 16) for s in generated) == entries,
            tag + ": every ELF function must appear exactly once.",
        )
        audit = row["audit"]
        require(
            row["status"] == 0
            and "compile check: 0 functions with errors, 0 errors" in audit
            and "argument check: 0 calls " in audit
            and f"run check: {len(entries)} functions covered; not covered: none"
            in audit,
            tag + ": Fast compile/arity/coverage failed: " + audit[:500],
        )
        # Compile the actual outputs with strict target types, then execute both sides.
        record = compare(tools, image, text, d["arch"], entries, d["seed"])
        if profile == "records":
            checks["calls"] += record["calls"]
        checks["types"] += 1
        checks["functions"] += record["functions"]
        checks["machine"] += record["pairs"]
        evidence.append(dict(id=tag, **record))
    require(evidence, "No machine cases were checked.")
    if profile is None:
        require(
            any(row["changed_pages"] for row in evidence),
            "No observable record write exercised.",
        )
    if job["item"] == "call-slots":
        checks["abi"] = slot_checks(tools["cc"], results)
    return checks, evidence


def main():
    source, out = map(Path, sys.argv[1:3])
    require(sys.argv[3:] in ([], ["--replay"]), "Unexpected checker arguments.")
    job = k.load(source / "job.json")
    try:
        checks, _ = accept(
            source, out, job, k.load(k.ROOT / "tools.json"), replay=bool(sys.argv[3:])
        )
        print(json.dumps(checks))
    except (ValueError, TypeError, KeyError, RecursionError) as exc:
        print(job["initial"])
        sys.exit(k.diagnostic(exc))
