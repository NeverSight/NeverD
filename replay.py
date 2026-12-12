import hashlib
import json
import os
import platform
import signal
import subprocess
from pathlib import Path

assert platform.system() == "Darwin" and platform.machine() == "arm64"
payload = Path("payload")
normal = b"drop 1\nguarded = 7\ndrop 2\nraise_here = 1\ndone\n"
panic = b"drop 1\nguarded = 7\ndrop 2\nraise_here = 1\nhook\n"
receipts = []
success = True
for command in [[], ["callee"], ["here"]]:
    original = None
    for program in ["original", "translated-llvm", "translated-high"]:
        path = payload / program
        run = subprocess.run([str(path), *command], stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, timeout=30)
        got = (run.returncode, run.stdout, run.stderr)
        if original is None:
            original = got
        match = got == original
        if program == "original":
            match = (run.stdout == (panic if command else normal) and
                     run.returncode == (-signal.SIGABRT if command else 0))
        success &= match
        record = dict(program=program, args=command, status=run.returncode,
                      stdout=run.stdout.decode("utf-8", "backslashreplace"),
                      stderr=run.stderr.decode("utf-8", "backslashreplace"),
                      sha256=hashlib.sha256(path.read_bytes()).hexdigest(),
                      matches=match)
        print(json.dumps(record, sort_keys=True), flush=True)
        receipts.append(record)
Path("receipts.json").write_text(json.dumps(dict(host=platform.platform(),
                                              machine=platform.machine(),
                                              receipts=receipts), indent=2))
raise SystemExit(0 if success else 1)
