"""Check both generated files independently of the converter and its rules."""

import json
from pathlib import Path
import sys

source, out = map(Path, sys.argv[1:])
row = json.loads(source.read_text(encoding="utf-8"))
code, count = row["code"], row["quantity"]
if {file.name for file in out.iterdir()} != {"row.csv", "quantity.bin"}:
    sys.exit("Expected exactly row.csv and quantity.bin.")
if (out / "quantity.bin").read_bytes() != count.to_bytes(4, "little"):
    sys.exit("Incorrect binary quantity.")
lines = (out / "row.csv").read_text(encoding="utf-8").splitlines()
if lines != ["code,quantity", f"{code},{count}"]:
    sys.exit(
        f"Code mismatch at {row['source']}: expected code {code!r}; actual CSV: {lines!r}. Preserve leading zeroes."
    )
print(json.dumps({"files": 2}))
