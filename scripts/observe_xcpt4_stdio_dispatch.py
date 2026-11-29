"""Observe two different SEH filter outcomes in the original, pinned PE32 xcpt4."""

import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

from observe_xcpt4_onexit import (
    FIXTURE_NAME, FIXTURE_SHA256, UCRT_SHA256, digest, marker, parse_markers,
)


def matches_bytes(address, data):
    tests = []
    while data:
        size = 4 if len(data) >= 4 else 2 if len(data) >= 2 else 1
        load = {1: "by", 2: "wo", 4: "poi"}[size]
        value = int.from_bytes(data[:size], "little")
        tests.append(f"({load}({address}) == {value:#x})")
        address += f"+{size:#x}"
        data = data[size:]
    return " and ".join(tests)


def observations():
    commands = [".expr /s masm", "sxd 0xc0000095"]
    groups = {}

    def record(name, fields):
        groups[name] = fields
        commands.append(marker(name, fields))

    def stop(address):
        commands.extend(["bp /1 " + address, "g",
                         ".if (@eip != (" + address + ")) { .echo XCPT4_UNEXPECTED_STOP; qd }"])

    def app(rva):
        return f"@$t3+{rva:#x}"

    stop("@$exentry")
    commands.extend(["r $t3 = @$exentry-0x6e36", "r $t1 = poi(@$t3+0x8000)",
                     "r $t2 = poi(@$t3+0x80fc)-0x7a170"])
    exports = {
        "iob": "poi(@$t3+0x80fc) == @$t2+0x7a170",
        "formatter": "poi(@$t3+0x80f8) == @$t2+0x276c0",
        "app_type": "poi(@$t3+0x80c4) == @$t2+0x85a00",
        "same_raise": "poi(@$t3+0x8000) == @$t1",
    }
    record("LOADER", exports)

    stop(app(0x15b5))
    commands.extend(["r $t4 = @esp", "r $t5 = @ebp"])
    frame = {"parent": "@ebp == @$t5", "chain": "poi(@$teb) == @$t5-0x10"}
    first_format = matches_bytes("@$t3+0xa000", b"Start of exception test\n\0")
    record("FIRST", {**exports, **frame, "pointer": "poi(@esp) == @$t3+0xa000",
                     "bytes": first_format, "options": "poi(@$t3+0xb558) == 0x24",
                     "high_options": "poi(@$t3+0xb55c) == 0"})

    stop("@$t2+0x7a170")
    record("IOB", {"index": "poi(@esp+4) == 1", "caller": "poi(@esp) == @$t3+0x460e"})
    stop(app(0x460e))
    commands.append("r $t7 = @eax")
    record("STDOUT", {"file": "@$t7 == @$t2+0x103ae8"})
    stop("@$t2+0x276c0")
    record("FORMATTER", {"caller": "poi(@esp) == @$t3+0x45e5",
                         "options": "poi(@esp+4) == 0x24", "high_options": "poi(@esp+8) == 0",
                         "stdout": "poi(@esp+0xc) == @$t7", "format": "poi(@esp+0x10) == @$t3+0xa000",
                         "locale": "poi(@esp+0x14) == 0", "arguments": "poi(@esp+0x18) == @$t4+4"})
    # These are physical call returns, interleaved with the FWAIT in test 2.
    for index, (rva, length) in enumerate(((0x15ba, 24), (0x15e6, 12), (0x1651, 10),
                                           (0x165e, 12), (0x16bd, 10), (0x16ca, 12))):
        if index == 4:
            stop(app(0x1679))
            record("WAIT", {**frame, "level_one": "poi(@ebp-4) == 1"})
        stop(app(rva))
        fields = {**frame, "length": f"@eax == {length:#x}", "same_raise": exports["same_raise"]}
        if index == 0:
            fields.update(stack="@esp == @$t4", format=first_format)
        record("PRINT_" + str(index), fields)

    minus_one = "(wo(@ebp-0x1c) == 0xffff) and (wo(@ebp-0x1a) == 0xffff)"
    result_minus_one = "((@eax & 0xffff) == 0xffff) and (((@eax >> 0x10) & 0xffff) == 0xffff)"
    for index, (call, returned, filter_rva, filter_ret, level) in enumerate((
            (0x16f0, 0x16f6, 0x1700, 0x1703, 2), (0x176d, 0x1773, 0x177d, 0x1780, 3))):
        stop(app(call))
        record("RAISE_" + str(index), {**exports, **frame, "level": f"poi(@ebp-4) == {level}",
               "code": "(wo(@esp) == 0x95) and (wo(@esp+2) == 0xc000)", "flags": "poi(@esp+4) == 0",
               "count": "poi(@esp+8) == 0", "arguments": "poi(@esp+0xc) == 0"})
        stop("@$t1")
        record("API_" + str(index), {"target": "@eip == @$t1", "caller": f"poi(@esp) == {app(returned)}"})
        if index == 0:
            commands.extend([".echo XCPT4_EXPORT_BEGIN", "ln @$t1", ".echo XCPT4_EXPORT_END"])
        stop(app(filter_rva))
        record("FILTER_" + str(index), {"parent": frame["parent"],
               "counter": "poi(@ebp-0x1c) == 1" if index else minus_one})
        stop(app(filter_ret))
        record("DECISION_" + str(index), {"result": "@eax == 1" if index else result_minus_one})
        if index == 0:
            stop(app(returned))
            record("CONTINUED", {**frame, "level": "poi(@ebp-4) == 2", "counter": minus_one})
        else:
            stop(app(0x1781))
            record("HANDLER", {"parent": frame["parent"], "counter": "poi(@ebp-0x1c) == 1"})
            stop(app(0x1794))
            record("HANDLED", {**frame, "counter": "poi(@ebp-0x1c) == 2",
                               "level_reset": "(wo(@ebp-4) == 0xffff) and (wo(@ebp-2) == 0xffff)"})
    commands.append("qd")
    return commands, groups


def main():
    native = json.loads(Path("xcpt4.json").read_text(encoding="utf-8-sig"))
    trace = json.loads(Path("xcpt4-modules.json").read_text(encoding="utf-8-sig"))
    fixture = Path(trace["modules"][FIXTURE_NAME]["file"]).resolve()
    provider = Path(trace["modules"]["ucrtbase.dll"]["file"])
    cases = {"passed": 85, "skipped": [29, 58, 61, 87, 89]}
    if (fixture.name != FIXTURE_NAME or digest(fixture) != FIXTURE_SHA256 or native["sha256"] != FIXTURE_SHA256
            or trace["image_sha256"] != FIXTURE_SHA256 or digest(provider) != UCRT_SHA256
            or trace["modules"]["ucrtbase.dll"]["sha256"] != UCRT_SHA256
            or native["cases"] != cases or trace["cases"] != cases):
        raise ValueError("Expected the qualified original executable, UCRT and ordinary Windows transcript")

    debugger = Path(os.environ["ProgramFiles(x86)"]) / "Windows Kits/10/Debuggers/x86/cdb.exe"
    steps, groups = observations()
    with tempfile.TemporaryDirectory() as directory:
        commands = Path(directory) / "observe.txt"
        commands.write_text("\n".join(steps) + "\n", encoding="ascii")
        result = subprocess.run([str(debugger), "-hd", "-y", directory, "-cf", str(commands), str(fixture)],
                                stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, errors="replace", timeout=120, check=True)
    rows = parse_markers(result.stdout, groups)
    for name, values in rows.items():
        if not all(values.values()):
            raise ValueError(f"The original call or frame differed at {name}: {values}")
    block = re.search(r"^XCPT4_EXPORT_BEGIN\s*$\n(.*?)^XCPT4_EXPORT_END\s*$",
                      result.stdout, re.MULTILINE | re.DOTALL)
    export = (re.search(r"\b((?:KERNELBASE|KERNEL32)!RaiseException(?:Stub)?)(?:\+0x0)?\s*(?:\||$)",
                        block[1], re.MULTILINE | re.IGNORECASE) if block else None)
    if not export:
        raise ValueError("The reached IAT target was not identified at the named Windows export: "
                         + (block[1][-400:] if block else "missing symbol query"))
    if digest(fixture) != FIXTURE_SHA256 or digest(provider) != UCRT_SHA256:
        raise ValueError("An observed image changed")
    owner = trace["modules"][export[1].split("!")[0].lower() + ".dll"]
    if owner["machine"] != "i386" or digest(Path(owner["file"])) != owner["sha256"]:
        raise ValueError("The Windows export owner differs from the original PE32 load")
    record = dict(fixture=FIXTURE_SHA256, ucrt=UCRT_SHA256, debugger=digest(debugger), api_module=owner["sha256"],
                  windows=trace["os_version"], cases=cases, raise_export=export[1], observations=rows)
    Path("xcpt4-stdio-dispatch.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")
    print(f"{len(rows)} fixed observations passed on {export[1]}")


if __name__ == "__main__":
    main()
