"""Compare two original PE32 memory faults and all case outcomes on Windows."""
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from check_windows_xcpt4_source import check_runtime
from observe_xcpt4_onexit import FIXTURE_NAME, FIXTURE_SHA256, UCRT_SHA256, digest


def main():
    original = json.loads(Path("xcpt4.json").read_text(encoding="utf-8-sig"))
    modules = json.loads(Path("xcpt4-modules.json").read_text(encoding="utf-8-sig"))
    fixture = Path("original-case/corpus/windows-eh/msvc/vs2019/x86/native/no-gs/o0/windows-seh-tests") / FIXTURE_NAME
    if digest(fixture) != FIXTURE_SHA256 or modules["image_sha256"] != FIXTURE_SHA256:
        raise ValueError("Unexpected original PE32 test program")
    if original["sha256"] != FIXTURE_SHA256 or modules["modules"]["ucrtbase.dll"]["sha256"] != UCRT_SHA256:
        raise ValueError("Unexpected original run or UCRT")
    image = fixture.read_bytes()
    pe = struct.unpack_from("<I", image, 60)[0]
    if struct.unpack_from("<I", image, pe + 24 + 56)[0] != 0xe000:
        raise ValueError("Unexpected PE image extent")
    source = Path(__file__).with_suffix(".c").resolve()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "observe.exe"
        subprocess.run(["clang", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", source, "-o", exe], check=True)
        run = subprocess.run([exe], capture_output=True, text=True, timeout=100)
    rows = []
    for line in run.stderr.splitlines():
        match = re.fullmatch(r"XCPT4_FAULT ([0-9a-f]+) ([01]) ([0-9]+) ([01])", line)
        if not match:
            raise ValueError(f"Unexpected observer diagnostic: {line}")
        rows.append(dict(rva=int(match[1], 16), first_chance=int(match[2]), access=int(match[3]), null=int(match[4])))
    cases = check_runtime(dict(stdout=run.stdout, stderr="", exit_code=run.returncode), pe32=True)
    if cases != original["cases"] or run.stdout.splitlines() != original["stdout"].splitlines():
        raise ValueError("Observed and ordinary Windows transcripts differ")
    for rva in (0x468e, 0x590e, 0x5c45, 0x5f1a):
        hits = [event for event in rows if event["rva"] == rva]
        if not hits or any((e["first_chance"], e["access"], e["null"]) != (1, 0, 1) for e in hits):
            raise ValueError(f"Missing first-chance null read at RVA {rva:#x}: {rows}")
    if digest(fixture) != FIXTURE_SHA256:
        raise ValueError("The observed PE32 executable changed")
    product = dict(fixture=FIXTURE_SHA256, provider=UCRT_SHA256, os=modules["os_version"],
                   cases=cases, original_sha256=digest(Path("xcpt4.json")), events=rows, observer=digest(source))
    Path("xcpt4-nested-faults.json").write_text(json.dumps(product, indent=2) + "\n", encoding="utf-8")
    print(f"Matched {len(rows)} first-chance observations and all 90 cases")


if __name__ == "__main__":
    main()
