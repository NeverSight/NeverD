"""Convert one inventory record. The optional last argument is data, not code."""

import json
from pathlib import Path
import sys

source, rules, out, *proposals = map(Path, sys.argv[1:])
row = json.loads(source.read_text(encoding="utf-8"))
site = row["source"]
separator = json.loads((rules / "separators.json").read_text(encoding="utf-8"))[site]
width = json.loads((rules / "widths.json").read_text(encoding="utf-8"))[site]

if proposals:
    patch = json.loads(proposals[0].read_text(encoding="utf-8"))
    field, value = patch.get("field"), patch.get("value")
    if set(patch) != {"field", "value"}:
        sys.exit("Expected exactly two fields: field and value.")
    if field == "width" and type(value) is int and 1 <= value <= 12:
        width = value
    elif field == "separator" and value in (",", ";", "|", "\t"):
        separator = value
    else:
        sys.exit("Use an integer width between 1 and 12 or one supported separator.")

parts = row["record"].split(separator)
if len(parts) != 2 or not all(part.isdecimal() for part in parts):
    sys.exit(
        f"Split error at {site}: raw record {row['record']!r} cannot be split into two numbers by {separator!r}."
    )
code, quantity = parts[0].zfill(width), int(parts[1])
(out / "row.csv").write_bytes(f"code,quantity\n{code},{quantity}\n".encode())
(out / "quantity.bin").write_bytes(quantity.to_bytes(4, "little"))
