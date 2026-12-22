"""Build a new rule directory from the verified items, never edit the live one."""

import json
from pathlib import Path
import sys

base, repairs, pending = map(Path, sys.argv[1:])
keys = {"width": "widths.json", "separator": "separators.json"}
rules = {
    k: json.loads((base / filename).read_text(encoding="utf-8"))
    for k, filename in keys.items()
}
for item in json.loads(repairs.read_text(encoding="utf-8"))["fixes"]:
    site = json.loads(Path(item["input"]).read_text(encoding="utf-8"))["source"]
    fix = item["proposal"]
    field, value = fix["field"], fix["value"]
    if field == "width" and type(value) is int and 1 <= value <= 12:
        rules["width"][site] = value
    elif field == "separator" and value in (",", ";", "|", "\t"):
        rules["separator"][site] = value
    else:
        sys.exit("Unsupported rule; refusing to update the toolchain.")
for field, filename in keys.items():
    (pending / filename).write_text(
        json.dumps(rules[field], sort_keys=True) + "\n", encoding="utf-8"
    )
