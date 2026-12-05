"""Compare a fresh child with an in-process stdout mode control."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

exe = Path(sys.argv[1]).resolve()
out = Path(sys.argv[2])
out.mkdir(exist_ok=True)
system_ucrt = Path(os.environ["SystemRoot"]) / "SysWOW64" / "ucrtbase.dll"
report = {"exe_sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
          "ucrt": str(system_ucrt), "ucrt_sha256": hashlib.sha256(system_ucrt.read_bytes()).hexdigest(),
          "cases": []}
for destination in ("file", "pipe"):
    for launcher in ("self", "spawn", "win32"):
        for index, requested in enumerate(("text", "binary", "utf8", "utf16")):
            argv = [str(exe), launcher, str(index)]
            path = out / f"{destination}-{launcher}-{requested}.out"
            if destination == "file":
                with path.open("wb") as stdout:
                    proc = subprocess.run(argv, stdin=subprocess.DEVNULL, stdout=stdout, stderr=subprocess.PIPE, timeout=30)
                payload = path.read_bytes()
            else:
                proc = subprocess.run(argv, stdin=subprocess.DEVNULL, capture_output=True, timeout=30)
                payload = proc.stdout
                path.write_bytes(payload)
            assert proc.returncode == 0, (argv, proc.returncode, proc.stderr)
            mode, value, callbacks, error, flush, reserved, handle = map(int, proc.stderr.split())
            report["cases"].append(dict(destination=destination, launcher=launcher, requested=requested,
                                        mode=mode, result=value, callbacks=callbacks, errno=error,
                                        flush=flush, reserved_bytes=reserved, handle_type=handle,
                                        stdout=payload.hex()))
            (out / "results.json").write_text(json.dumps(report, indent=2) + "\n")
for row in report["cases"]:
    assert row["handle_type"] == {"file":1, "pipe":3}[row["destination"]], row
    if row["launcher"] == "spawn":
        assert row["reserved_bytes"] > 0, row
    if row["launcher"] == "win32":
        assert row["reserved_bytes"] == 0, row
    if row["launcher"] == "self" and row["requested"] in ("utf8", "utf16"):
        assert row["result"] == -1 and row["callbacks"] == 1 and row["errno"] == 22 and row["stdout"] == "", row
    else:
        assert row["mode"] in (0x4000, 0x8000) and row["result"] == 24 and row["flush"] == row["callbacks"] == 0, row
        expected = b"Start of exception test" + (b"\r\n" if row["mode"] == 0x4000 else b"\n")
        assert bytes.fromhex(row["stdout"]) == expected, row
print("Verified", len(report["cases"]), "original-statement and inheritance controls")
