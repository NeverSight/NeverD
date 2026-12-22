"""Assemble only the verified function edits in Harness's private staging directory."""

from pathlib import Path
import sys

import contract as k
from machine import require


def main():
    base, fixes, pending = map(Path, sys.argv[1:])
    script = k.Script.read(base)
    seen = set()
    for item in k.load(fixes)["fixes"]:
        label = item["id"]
        job = k.load(Path(item["input"]) / "job.json")
        require(label not in seen and label == job["item"], "Invalid or repeated role.")
        script.change(label, item["proposal"])
        seen.add(label)
    (pending / k.SCRIPT).write_text(script.text())
    require(
        k.Script.read(pending).code == script.code, "Invalid assembled Fast script."
    )
