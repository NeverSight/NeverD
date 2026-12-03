"""Read the original PE's format bytes, import bindings and page access at three native call boundaries."""
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
from tempfile import TemporaryDirectory

from check_windows_registration_rewrite import PE32
from observe_xcpt4_onexit import FIXTURE_NAME, FIXTURE_SHA256, UCRT_SHA256, digest, marker
from observe_xcpt4_stdio_dispatch import matches_bytes


def formats(pe):
    _, start, extent, offset, size = next(s for s in pe.sections if s[0] == ".text")
    code = pe.data[offset:offset + min(size, extent)]
    fixups = pe.relocation_fields()
    found = []
    for i in range(len(code) - 9):
        if code[i] != 0x68 or code[i + 5] != 0xe8 or start + i + 1 not in fixups:
            continue
        target = start + i + 10 + struct.unpack_from("<i", code, i + 6)[0]
        if target != 0x45f0:
            continue
        rva = struct.unpack_from("<I", code, i + 1)[0] - pe.base
        at = pe.raw(rva, 1)
        end = pe.data.index(b"\0", at) + 1
        if pe.raw(rva, end - at) != at:
            raise ValueError("Literal crosses a raw-backed section")
        found.append((start + i + 5, rva, pe.data[at:end]))
    if len(found) != 291 or len({r for _, r, _ in found}) != len(found):
        raise ValueError("Unexpected direct format inventory")
    return found


def region(text, name):
    match = re.search(r"^XCPT4_PAGE_" + name + r"_BEGIN\s*$([\s\S]*?)^XCPT4_PAGE_"
                      + name + r"_END\s*$", text, re.MULTILINE)
    if not match:
        raise ValueError("Missing native page query for " + name)
    result = {}
    for field in ("State", "Protect", "Type"):
        value = re.search(r"^\s*" + field + r":\s*(?:0x)?([0-9a-fA-F]+)\b", match[1], re.MULTILINE)
        if value is None and field == "Type" and result.get("state") == 0x10000:
            continue
        if value is None:
            raise ValueError(("Incomplete native page query", name, field, match[1][-700:]))
        result[field.lower()] = int(value[1], 16)
    return result


def commands(pe, ucrt, values):
    entry = pe.u32(pe.optional + 16)
    steps = [".expr /s masm", "sxd *", "sxd av", "sxd 0xc0000094", "sxd 0xc000001d",
             "sxd 0xc0000095", "bp /1 @$exentry", "g", f"r $t3 = @$exentry-{entry:#x}"]
    pages = sorted({rva & ~0xfff for _, rva, _ in values}
                   | {(rva + len(data) - 1) & ~0xfff for _, rva, data in values}
                   | {0x8000, 0x1000})
    points = (("main", 0x1580), ("case69", 0x5430), ("case79", 0x6610))
    for name, rva in points:
        address = f"@$t3+{rva:#x}"
        steps += [f"bp /1 {address}", "g", f".if (@eip != ({address})) {{ .echo WRONG_CONTEXT_STOP; qd }}"]
        fields = {n: f"poi(@$t3+{slot:#x}) == ucrtbase+{ucrt.entry(symbol):#x}" for n, slot, symbol in
                  (("iob", 0x80fc, b"__acrt_iob_func"), ("formatter", 0x80f8, b"__stdio_common_vfprintf"),
                   ("app_type", 0x80c4, b"_set_app_type"))}
        fields["option_lo"] = "poi(@$t3+0xb558)"
        fields["option_hi"] = "poi(@$t3+0xb55c)"
        steps.append(marker("IMPORTS_" + name, fields))
        steps.extend([".echo XCPT4_RAISE_" + name + "_BEGIN", "ln poi(@$t3+0x8000)",
                      ".echo XCPT4_RAISE_" + name + "_END"])
        for i, (_, start, data) in enumerate(values):
            steps.append(marker(f"FORMAT_{name}_{i}", {"valid": matches_bytes(f"@$t3+{start:#x}", data)}))
        for suffix, addr in [("zero", "0"), *((f"r{r:x}", f"@$t3+{r:#x}") for r in pages)]:
            tag = f"XCPT4_PAGE_{name}_{suffix}"
            steps.extend([".echo " + tag + "_BEGIN", "!vprot " + addr, ".echo " + tag + "_END"])
    return [*steps, "qd"], points, pages


def main():
    modules = json.loads(Path("xcpt4-modules.json").read_text(encoding="utf-8-sig"))
    native = json.loads(Path("xcpt4.json").read_text(encoding="utf-8-sig"))
    fixture = Path(modules["modules"][FIXTURE_NAME]["file"]).resolve()
    provider = Path(modules["modules"]["ucrtbase.dll"]["file"])
    if (digest(fixture) != native["sha256"] or native["sha256"] != FIXTURE_SHA256
            or digest(provider) != UCRT_SHA256 or native["cases"] != modules["cases"]):
        raise ValueError("Unexpected original Windows executable or provider")
    pe = PE32(fixture.read_bytes())
    values = formats(pe)
    steps, points, pages = commands(pe, PE32(provider.read_bytes()), values)
    cdb = Path(os.environ["ProgramFiles(x86)"]) / "Windows Kits/10/Debuggers/x86/cdb.exe"
    with TemporaryDirectory() as directory:
        script = Path(directory) / "observe.txt"
        script.write_text("\n".join(steps) + "\n", encoding="ascii")
        proc = subprocess.run([cdb, "-hd", "-y", directory, "-cf", script, fixture], cwd=directory,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                              encoding="utf-8", errors="replace", timeout=130)
    if proc.returncode or digest(fixture) != FIXTURE_SHA256:
        raise ValueError(("Original Windows observation failed", proc.returncode))
    results = {}
    for name, rva in points:
        checked = re.findall(r"^XCPT4_FORMAT_" + name + r"_(\d+) valid=(\d+)\s*$", proc.stdout, re.M)
        if checked != [(str(i), "1") for i in range(len(values))]:
            raise ValueError(("Changed or unreadable application literal", name,
                              [i for i, ok in checked if ok != "1"][:8], len(checked)))
        imports = re.findall(r"^XCPT4_IMPORTS_" + name
                             + r" iob=(\d) formatter=(\d) app_type=(\d) option_lo=(\d+) option_hi=(\d+)\s*$", proc.stdout, re.M)
        if len(imports) != 1 or imports[0][:3] != ("1", "1", "1"):
            raise ValueError(("UCRT export or stdout options", name, imports))
        export = re.search(r"^XCPT4_RAISE_" + name + r"_BEGIN\s*$([\s\S]*?)^XCPT4_RAISE_"
                           + name + r"_END\s*$", proc.stdout, re.M)
        target = re.search(r"\b((?:KERNELBASE|KERNEL32)!RaiseException(?:Stub)?)(?:\+0x0)?\s*(?:\||$)",
                           export[1], re.IGNORECASE | re.MULTILINE) if export else None
        if not target:
            raise ValueError(("Unresolved RaiseException", name))
        zero = region(proc.stdout, name + "_zero")
        mapped = {hex(page): region(proc.stdout, name + f"_r{page:x}") for page in pages}
        if zero["state"] != 0x10000 or any(r["state"] != 0x1000 or r["type"] != 0x1000000 for r in mapped.values()):
            raise ValueError(("Unexpected null or image-page state", name, zero, mapped))
        results[name] = dict(rva=rva, literal_count=len(checked), raise_export=target[1],
                             checked_ucrt_exports=3, stdout_options=[int(v) for v in imports[0][3:]],
                             null_page=zero, pages=mapped)
    inventory = [[hex(call), hex(rva), len(data), hashlib.sha256(data).hexdigest()] for call, rva, data in values]
    record = dict(fixture=FIXTURE_SHA256, ucrt=UCRT_SHA256, windows=modules["os_version"], debugger=digest(cdb),
                  cases=native["cases"], literals=inventory, results=results)
    Path("xcpt4-main-environment.json").write_text(json.dumps(record, indent=2) + "\n")
    print("Checked", len(values), "original literals, eager imports and page access at", len(points), "boundaries")


if __name__ == "__main__":
    main()
