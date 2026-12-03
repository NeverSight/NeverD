"""Observe the order and the shared scalar of the two original nested SEH cases."""
import json
import os
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory

from observe_xcpt4_onexit import FIXTURE_NAME, FIXTURE_SHA256, UCRT_SHA256, digest, marker


def steps():
    commands = [".expr /s masm", "sxd *", "sxd av", "sxd 0xc0000094", "sxd 0xc000001d", "sxd 0xc0000095",
                "bp /1 @$exentry", "g", "r $t3 = @$exentry-0x6e36"]
    points = []

    def at(rva, case, action, expected, owner, extra=None, keep=()):
        name = "SCOPE" + str(len(points))
        pc = f"@$t3+0x{rva:x}"
        commands.extend(["bp /1 " + pc, "g", ".if (@eip != (" + pc + ")) { .echo WRONG_SCOPE_STOP; qd }", *keep])
        parent = owner == "parent"
        fields = {"frame": "@ebp == @$t4" if parent else "@ebp == @$t6",
                  "word": "poi(@$t5)", "level": "wo(@ebp-4)"}
        if extra:
            fields.update(extra)
        points.append((name, case, action, rva, expected, tuple(fields)))
        commands.append(marker(name, fields))

    for case, call, fault in ((69, 0x5430, 0x468e), (79, 0x6610, 0x590e)):
        at(call, case, "call", 0, "parent",
           {"word_argument": "poi(@esp) == @ebp-0x1c", "zero_argument": "poi(@esp+4) == 0"},
           ("r $t4 = @ebp", "r $t5 = @ebp-0x1c"))
        at(fault, case, "faulting_read", 0, "child",
           {"argument": "poi(@ebp+8) == @$t5", "zero": "(@eax == 0) and (poi(@ebp+0xc) == 0)",
            "caller": "poi(@ebp) == @$t4"}, ("r $t6 = @ebp",))
        if case == 69:
            at(0x46e1, case, "filter", 0, "child")
            at(0x470a, case, "filter_return", 1, "child", {"select": "@eax == 1"})
            at(0x46ad, case, "finally", 1, "child")
            at(0x46d7, case, "finally_return", 2, "child")
            at(0x470b, case, "handler", 2, "child")
            at(0x5435, case, "normal_return_to_caller", 2, "parent")
        else:
            for search in (1, 2):
                at(0x5966, case, f"child_filter_{search}", search - 1, "child")
                at(0x5982, case, f"child_filter_return_{search}", search, "child", {"search": "@eax == 0"})
                at(0x6621, case, f"parent_filter_{search}", search, "parent")
                at(0x6633, case, f"parent_filter_return_{search}", search, "parent", {"select": "@eax == 1"})
                if search == 1:
                    at(0x5926, case, "inner_finally", 1, "child")
                    at(0x5936, case, "fault_during_unwind", 1, "child", {"zero": "@eax == 0"})
            at(0x594f, case, "outer_finally", 2, "child")
            at(0x595c, case, "outer_finally_return", 2, "child")
            at(0x6634, case, "parent_handler", 2, "parent")
            at(0x6640, case, "parent_handler_increment", 3, "parent")
    commands.append("qd")
    return commands, points


def main():
    native = json.loads(Path("xcpt4.json").read_text(encoding="utf-8-sig"))
    modules = json.loads(Path("xcpt4-modules.json").read_text(encoding="utf-8-sig"))
    faults = json.loads(Path("xcpt4-nested-faults.json").read_text())
    fixture = Path(modules["modules"][FIXTURE_NAME]["file"]).resolve()
    cases = {"passed": 85, "skipped": [29, 58, 61, 87, 89]}
    if (digest(fixture) != FIXTURE_SHA256 or native["sha256"] != FIXTURE_SHA256 or native["cases"] != cases
            or modules["modules"]["ucrtbase.dll"]["sha256"] != UCRT_SHA256 or faults["cases"] != cases
            or [x["rva"] for x in faults["events"]] != [0x468e, 0x590e, 0x5936]):
        raise ValueError("The original PE32 program or its native exception outcomes changed")
    cdb = Path(os.environ["ProgramFiles(x86)"]) / "Windows Kits/10/Debuggers/x86/cdb.exe"
    commands, points = steps()
    with TemporaryDirectory() as tmp:
        file = Path(tmp) / "observe.txt"
        file.write_text("\n".join(commands) + "\n", encoding="ascii")
        proc = subprocess.run([str(cdb), "-hd", "-y", tmp, "-cf", str(file), str(fixture)],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", timeout=180)
    rows = []
    for name, case, action, rva, expected, keys in points:
        text = re.findall(r"^XCPT4_" + name + r" ([a-z0-9_]+=[0-9]+(?: [a-z0-9_]+=[0-9]+)*)\s*$",
                          proc.stdout, re.MULTILINE)
        if len(text) != 1:
            # Keep classifier evidence from CDB without returning process addresses.
            missing = "unexpected debugger stop" if re.search(r"^WRONG_SCOPE_STOP", proc.stdout, re.M) else "missing marker"
            events = re.findall(r"\(.*?\): ([^\r\n]+?)(?: \(first chance\)| \(second chance\))", proc.stdout)
            raise ValueError((case, action, missing, events[-4:]))
        fields = {a: int(b) for a, b in (part.split("=") for part in text[0].split())}
        if (tuple(fields) != keys or fields["word"] != expected or fields["level"] not in (0, 1, 2, 0xffff)
                or any(v != 1 for k, v in fields.items() if k not in ("level", "word"))):
            raise ValueError((case, action, expected, fields))
        rows.append(dict(case=case, action=action, rva=rva, counter=fields["word"],
                         try_level=-1 if fields["level"] == 0xffff else fields["level"]))
    if proc.returncode or digest(fixture) != FIXTURE_SHA256:
        raise ValueError(("debugger exit", proc.returncode))
    result = dict(fixture=FIXTURE_SHA256, provider=UCRT_SHA256, debugger=digest(cdb),
                  cases=cases, windows=modules["os_version"], observations=rows)
    Path("xcpt4-scope-order.json").write_text(json.dumps(result, indent=2) + "\n")
    print(f"Confirmed {len(rows)} scope and caller-word observations")


if __name__ == "__main__":
    main()
