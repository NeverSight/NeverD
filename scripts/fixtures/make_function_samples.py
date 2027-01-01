#!/usr/bin/env python3
"""Generate freestanding C fixtures and independent unsigned return oracles.

Default: five existing regression functions and six new functions. --extended:
keep the regressions and expand 20 generator families to five configurations
each. These are 100 correlated source variants, not 100 independent algorithms.
"""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
from pathlib import Path
import random
import shutil


ROOT = Path(__file__).resolve().parents[2]
CASES = "tools/neverd-harness/examples/fast-acceptance/cases"
FIXTURE_REV = "1413e68734780da19cec6ab106319cc9b39172ec"
HEADER = """// Copyright (C) 2026 NeverD contributors (https://github.com/NeverSight/NeverD)
// SPDX-License-Identifier: AGPL-3.0-only
// Standalone integer fixture prepared by make_function_samples.py, 2026-12-31.
typedef unsigned long long u64;
#define FN __attribute__((noinline, used)) u64
"""
MAX = 2**64 - 1
HIGH = 2**63


# Split by generator, not parameter. Python uses unbounded arithmetic, followed
# by one final reduction to the return type. Never evaluate a C string here.
# Each tuple: family, split, configurations, C return expression, Python oracle.
FAMILIES = (
    ("bundles", "train", (3, 5, 10, 24, 60), "x / {k}ULL * y + z",
     lambda x, y, z, k: divmod(x, k)[0] * y + z),
    ("channels", "train", (8, 16, 64, 256, 1024),
     "((y & {mask}ULL) * {k}ULL + (x & {mask}ULL)) * {k}ULL + (z & {mask}ULL)",
     lambda x, y, z, k: (y % k) * k**2 + (x % k) * k + z % k),
    ("discount", "valid", (2, 4, 5, 10, 20), "x >= y ? z - z / {k}ULL : z",
     lambda x, y, z, k: z - (z // k if x >= y else 0)),
    ("phase", "test", (7, 12, 24, 60, 365), "x % {k}ULL == y % {k}ULL ? z : 0",
     lambda x, y, z, k: z if (x - y) % k == 0 else 0),
    ("blend", "train", (10, 25, 50, 75, 90),
     "((x & 65535) * {k}ULL + (y & 65535) * {weight}ULL + 50) / 100 + z",
     lambda x, y, z, k: z + y % 65536 + ((x % 65536 - y % 65536) * k + 50) // 100),
    ("overtime", "train", (8, 12, 24, 40, 48),
     "x > y && x - y > {k}ULL ? (x - y - {k}ULL) * z : 0",
     lambda x, y, z, k: max(0, x - y - k) * z),
    ("page_delta", "train", (9, 12, 14, 16, 21),
     "(x >> {k}) == (y >> {k}) ? (x ^ y) & z : 0",
     lambda x, y, z, k: (x ^ y) & z if x // 2**k == y // 2**k else 0),
    ("batch", "train", (6, 12, 24, 50, 100), "(x & y) / {k}ULL * {k}ULL + z",
     lambda x, y, z, k: z + (x & y) - (x & y) % k),
    ("replace", "train", (16, 64, 256, 4096, 65536),
     "((x & ~{mask}ULL) | (y & {mask}ULL)) + z",
     lambda x, y, z, k: x - x % k + y % k + z),
    ("polynomial", "train", (2, 3, 5, 10, 16), "(x * {k}ULL + y) * {k}ULL + z",
     lambda x, y, z, k: x * k**2 + y * k + z),
    ("stride", "train", (8, 16, 24, 32, 64), "x % {k}ULL + y * (z / {k}ULL)",
     lambda x, y, z, k: divmod(x, k)[1] + y * divmod(z, k)[0]),
    ("approach", "train", (2, 3, 4, 8, 16), "x > z ? y : x + (z - x) / {k}ULL",
     lambda x, y, z, k: ((k - 1) * x + z) // k if x <= z else y),
    ("alignment", "train", (8, 16, 64, 512, 4096), "((x + y + {mask}ULL) & ~{mask}ULL) ^ z",
     lambda x, y, z, k: (-((-(x + y)) // k) * k) ^ z),
    ("tier", "train", (10, 25, 100, 500, 1000),
     "x < y ? 0 : ((x - y) / {k}ULL > z ? z : (x - y) / {k}ULL)",
     lambda x, y, z, k: min(z, max(0, x - y) // k)),
    ("tick", "train", (7, 12, 24, 60, 1000), "x + (y % {k}ULL > z)",
     lambda x, y, z, k: x + int(divmod(y, k)[1] > z)),
    ("step", "train", (1, 2, 5, 10, 20),
     "x > y || y - x < {k}ULL ? y + z : x + {k}ULL + z",
     lambda x, y, z, k: min(y, x + k) + z),
    ("digits", "valid", (10, 100, 1000, 10000, 100000),
     "(x / {k}ULL) % 10 + (y / {k}ULL) % 10 + z",
     lambda x, y, z, k: (x % (10 * k)) // k + (y % (10 * k)) // k + z),
    ("ordered", "valid", (2, 16, 64, 256, 1024), "x >= y && y >= z && x - z <= {k}ULL ? y : 0",
     lambda x, y, z, k: y if z <= y <= x <= z + k else 0),
    ("raster", "test", (4, 10, 32, 80, 192), "((x / {k}ULL) & 1) ? y : z",
     lambda x, y, z, k: z if x % (2 * k) < k else y),
    ("budget", "test", (5, 15, 30, 60, 90), "x < y && y <= z ? (z - y) / {k}ULL : x",
     lambda x, y, z, k: (z - y) // k if x < y <= z else x),
)


def vectors(symbol, expected, k):
    suites = {}
    primary = [(0, 0, 0), (MAX, MAX, MAX), (HIGH, HIGH - 1, 1), (1, 0, MAX),
               (k - 1, k, k + 1), (k, 0, k), (k + 1, 1, 1), (MAX, 63, 0), (0, k, 3 * k)]
    replay = [(65536, 16, 0), (0, MAX, HIGH), (MAX, 0, MAX), (HIGH - 1, HIGH, MAX),
              (k + 2, 1, k), (2 * k, k, MAX), (k, k, k), (1, 64, 1), (0, 1, 65536)]
    seen = set()
    for suite, boundary in (("primary", primary), ("replay", replay)):
        rng = random.Random(f"neverd-function-v1:{symbol}:{suite}")
        args = boundary + [tuple(rng.getrandbits(64) for _ in range(3))
                           for _ in range(32 - len(boundary))]
        rows = []
        for values in args:
            if values in seen:
                raise ValueError(f"duplicate input for {symbol}")
            seen.add(values)
            rows.append({"args": values, "expected": expected(*values) & MAX})
        suites[suite] = rows
    return suites


def fixture(name, digest):
    source = (ROOT / CASES / (name + ".c")).read_bytes()
    if sha256(source).hexdigest() != digest:
        raise ValueError(f"review the changed {name} fixture and its independent oracles first")
    return source.decode()


def generate(root: Path, extended=False):
    root.mkdir(parents=True, exist_ok=False)
    units = []

    def write(name, text):
        content = text.encode()
        (root / name).write_bytes(content)
        return {"path": name, "sha256": sha256(content).hexdigest()}

    def add(name, split, body, checks):
        existing = split == "regression"
        url = (f"https://github.com/NeverSight/NeverD/blob/{FIXTURE_REV}/{CASES}/{name}.c"
               if existing else f"local:scripts/fixtures/make_function_samples.py#{name}")
        units.append(dict(id=name, family=name, project="neverd" if existing else "generator-" + name,
                          revision=FIXTURE_REV if existing else "v1", license="AGPL-3.0-only",
                          source_url=url, split=split, usage="training" if split == "train" else "evaluation",
                          source=write(name + ".c", HEADER + body),
                          vectors=write(name + ".json", json.dumps(checks, sort_keys=True) + "\n")))

    bands = fixture("bands", "a251e0e9bd4fe1c44e9d27844ebe5da18d7f148c3ca2295ed84386f5a8311da7")
    add("bands", "regression", "#define RATE 441ULL\n" + bands, {
        "limit": vectors("limit", lambda x, y, z: y if x < y else min(x, z), 441),
        "distance": vectors("distance", lambda x, y, z: abs(x - y) * 441 + z, 441),
        "schedule": vectors("schedule", lambda x, y, z: x - z if x > z else max(0, y - z), 441),
        "window": vectors("window", lambda x, y, z: (x >> (y % 32)) % 256 + z, 32),
    })
    packing = fixture("packing", "f7c98a87103c8c2c7116b35129c2a05d763702633287067d0382c779edf077f1")
    # The first definition in this pinned file is volume. No calls or stores.
    add("packing", "regression", packing.partition("\n\n")[0] + "\n",
        {"volume": vectors("volume", lambda x, y, z: x * y + z, 16)})

    for name, split, configs, expression, oracle in FAMILIES:
        if not extended:
            count = {"bundles": 2, "channels": 2, "discount": 1, "phase": 1}.get(name, 0)
            if not count:
                continue
            configs = configs[:count]
        body, checks = [], {}
        for k in configs:
            symbol = f"{name}_{k}"
            code = expression.format(k=k, mask=k - 1, weight=100 - k)
            body.append(f"FN {symbol}(u64 x, u64 y, u64 z) {{ return {code}; }}\n")
            checks[symbol] = vectors(symbol, lambda x, y, z: oracle(x, y, z, k), k)
        add(name, split, "".join(body), checks)
    for filename in ("LICENSE", "NOTICE"):
        shutil.copyfile(ROOT / filename, root / filename)
    write("spec.json", json.dumps({"schema": "neverd.function.sources.v1", "units": units},
                                 indent=2, sort_keys=True) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--extended", action="store_true")
    args = parser.parse_args()
    try:
        generate(args.output_dir, args.extended)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print(args.output_dir / "spec.json")


if __name__ == "__main__":
    main()
