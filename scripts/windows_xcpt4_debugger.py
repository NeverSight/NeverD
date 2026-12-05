"""Read fixed xcpt4 frame checkpoints from one CDB or Wine/GDB execution."""

from __future__ import annotations

import math
import os
from pathlib import Path, PureWindowsPath
import re
import shutil
import struct
import subprocess
import tempfile
import time

if __package__:
    from .check_windows_xcpt4_source import check_runtime
    from . import windows_xcpt4_runtime as check
else:
    from check_windows_xcpt4_source import check_runtime
    import windows_xcpt4_runtime as check


WINE_LOAD = re.compile(r'^([\da-f]+):trace:loaddll:\w+ Loaded L"([^"]+)" at ([\da-f]+): (native|builtin)$',
                       re.I | re.M)
WINE_THREAD = re.compile(r"^([\da-f]+):(?:trace|warn|fixme|err):", re.I)
CDB_THREAD = re.compile(r"^\([\da-f]+\.([\da-f]+)\):", re.I)
# WoW64 logs dispatch through its 64-bit host and then its x86 guest. The
# guest record prints the 32-bit exception address as exactly eight digits.
GUEST_EXCEPTION = re.compile(r"^[\da-f]+:trace:seh:dispatch_exception code=([\da-f]+)\b"
                             r".* flags=[\da-f]+ addr=[\da-f]{8}$", re.I)
CDB_EXCEPTION = re.compile(r"^\([\da-f]+\.[\da-f]+\): .* - code ([\da-f]{8}) \(first chance\)$", re.I)
FILTER_SOURCE = {"filter_continue": "raise_continue_entry", "filter_handle": "raise_handle_entry"}


class Commands:
    def __init__(self, windows: bool):
        self.windows = windows
        self.base = "@$t0" if windows else "0x400000"
        self.bp = "@ebp" if windows else "(unsigned int)$ebp"
        self.sp = "@esp" if windows else "(unsigned int)$esp"
        self.teb = "@$teb" if windows else "$fs_base"

    def reg(self, name: str) -> str:
        if self.windows:
            return "@" + ("eip" if name == "pc" else name)
        return "(unsigned int)$" + name

    def load(self, addr: str, offset: int = 0) -> str:
        address = f"({addr}){offset:+#x}"
        return f"dwo({address})" if self.windows else f"*(unsigned int*)({address})"

    def marker(self, label: str) -> str:
        return ".echo NDX " + label if self.windows else f'printf "NDX {label}\\n"'

    def line(self, tag: str, values: list[str]) -> str:
        fmt = "NDX " + tag + " %08x" * len(values) + r"\n"
        return (".printf " if self.windows else "printf ") + f'"{fmt}", ' + ", ".join(values)

    def point(self, name: str) -> str:
        fields = [self.reg("pc"), self.bp, self.sp, self.reg("eax"),
                  *[self.load(self.bp, n) for n in (-24, -4, -28)], self.load(self.teb),
                  *[self.load(self.sp, n) for n in (0, 4, 8, 12)],
                  self.load(self.base, check.RAISE_SLOT)]
        if name == "scalar_wait":
            # EH3 scope records are three DWORDs. Read level one's enclosing
            # level, filter and handler from the table installed in this frame.
            scope_table = self.load(self.bp, -8)
            fields.extend(self.load(scope_table, n) for n in (12, 16, 20))
        return self.line("stop " + name, fields)

    def address(self, point: int | check.ImportEntry) -> str:
        if isinstance(point, check.ImportEntry):
            return self.load(self.base, point.slot)
        return f"{self.base}+{point:#x}"

    def first_stdio(self) -> list[str]:
        lines = []
        fields = [self.reg("pc"), self.sp, self.bp, self.reg("eax"),
                  *[self.load(self.sp, i * 4) for i in range(7)],
                  self.load(self.base, 0xb558), self.load(self.base, 0xb55c),
                  self.load(self.base, check.RAISE_SLOT), self.load(self.base, check.FORMAT_SLOT)]
        for name, location in check.STDIO_POINTS:
            address = self.address(location)
            lines.extend([f"bp /1 {address}" if self.windows else f"thbreak *({address})",
                          "g" if self.windows else "continue", self.line("stdio " + name, fields)])
        return lines

    def print_call(self, tag: str) -> list[str]:
        ret = self.load(self.sp)
        fmt = self.load(self.sp, 4)
        # The two persistent breakpoints also see output from child functions.
        # Only main's decoded caller PCs are in the supplied frame contract.
        inside = f"({ret} >= {self.base}+{check.MAIN[0]:#x})"
        inside += (" and " if self.windows else " && ") + f"({ret} < {self.base}+{check.MAIN[1]:#x})"
        fields = self.line("print " + tag, [self.reg("pc"), self.bp, self.sp,
                           *[self.reg(x) for x in ("ebx", "esi", "edi")],
                           self.load(self.teb), ret, fmt])
        body = [fields]
        for label, addr, count in (
                ("frame", f"({self.bp})-{check.LOCAL_BYTES:#x}", check.FRAME_BYTES // 4),
                ("iat", f"{self.base}+{check.IAT[0]:#x}", check.IAT[1] // 4),
                ("format", fmt, check.FORMAT_BYTES // 4)):
            body.append(self.marker(label))
            body.append(f"dd /c 4 {addr} L0n{count}" if self.windows else f"x/{count}wx {addr}")
        body.append(self.marker("end"))
        if self.windows:
            return [".if (" + inside + ") { " + "; ".join(body) + " }; gc"]
        return ["silent", "if " + inside, *body, "end", "continue", "end"]


def gdb_script() -> str:
    cmd = Commands(False)
    # The supported WoW64 launcher execs its Unix loader once. Installing
    # hardware stops after that exec retains them when the PE is mapped.
    lines = ["set confirm off", "set pagination off", "set disassembly-flavor intel",
             "set displaced-stepping off", "set disable-randomization off",
             "set auto-load off", "set debuginfod enabled off", "set auto-solib-add off",
             "set startup-with-shell on",
             "handle SIGUSR1 SIGUSR2 SIGPIPE SIGSEGV SIGBUS SIGFPE SIGILL nostop noprint pass",
             'starti "$NEVERD_XCPT4_IMAGE" > program.out', "catch exec", "continue", "delete breakpoints"]
    for rva, tag in ((check.PRINTF, "enter"), (check.PRINTF_RET, "leave")):
        lines.extend([f"hbreak *{cmd.base}+{rva:#x}", "commands", *cmd.print_call(tag)])
    for name, rva in check.POINTS:
        lines.extend([f"thbreak *({cmd.address(rva)})", "continue", cmd.point(name)])
        if name == "first_call":
            lines.extend(cmd.first_stdio())
    lines.append("continue")
    lines.append(r'printf "NDX exit %d\n", $_exitcode')
    return "\n".join(lines) + "\n"


def cdb_script(directory: Path) -> str:
    cmd = Commands(True)
    lines = [".expr /s masm", "sxn av", "sxn dz", "sxn 0xc0000095",
             "sxn 0xc000008e", "sxn 0xc0000094", "sxn *",
             "bp /1 @$exentry", "g", "r $t0 = @$exentry-0x6e36",
             ".echo NDX modules", "lmf", ".echo NDX modules_end"]
    for rva, tag in ((check.PRINTF, "enter"), (check.PRINTF_RET, "leave")):
        # Loading a fixed local command file avoids quoting a nested .printf
        # inside the breakpoint command and CDB's command-line length limit.
        sub = f"print-{tag}.txt"
        (directory / sub).write_text("\n".join(cmd.print_call(tag)) + "\n", encoding="ascii")
        lines.append(f'bp {cmd.base}+{rva:#x} "$$><{sub}"')
    for name, rva in check.POINTS:
        lines.extend([f"bp /1 {cmd.address(rva)}", "g"])
        if name == "first_call":
            lines.append(cmd.line("thread", ["@$tid"]))
        lines.append(cmd.point(name))
        if name == "first_call":
            lines.extend(cmd.first_stdio())
    lines.extend(["g", "q"])
    return "\n".join(lines) + "\n"


def thread_observations(log: str, image_name: str, windows: bool) -> str:
    if windows:
        owners = re.findall(r"^NDX thread ([\da-f]{8})\s*$", log, re.M | re.I)
        pattern = CDB_THREAD
    else:
        owners = [tid for tid, name, _, _ in WINE_LOAD.findall(log)
                  if PureWindowsPath(name).name.casefold() == image_name.casefold()]
        pattern = WINE_THREAD
    check.require(len(owners) == 1, "could not identify the original xcpt4 thread")
    owner = int(owners[0], 16)
    return "\n".join(line for line in log.splitlines()
                     if not (m := pattern.match(line)) or int(m[1], 16) == owner)


def read_observations(log: str) -> tuple[list, list, list]:
    points, calls, stdio = [], [], []
    header = None
    arrays: dict[str, bytearray] = {}
    label = None
    pending = False
    exceptions = []
    for raw in log.splitlines():
        line = raw.strip()
        if pending and (":seh:dispatch_exception " in line or "(first chance)" in line.lower()):
            raise ValueError("exception during a checked printf invocation")
        if points and points[-1][0] in FILTER_SOURCE.values():
            event = GUEST_EXCEPTION.search(line) or CDB_EXCEPTION.search(line)
            if event:
                exceptions.append(int(event[1], 16))
        if line.startswith("NDX stop "):
            fields = line.split()
            size = 19 if len(fields) >= 3 and fields[2] == "scalar_wait" else 16
            check.require(len(fields) == size, "incomplete xcpt4 checkpoint")
            name = fields[2]
            source = FILTER_SOURCE.get(name)
            if source is not None:
                check.require(points and points[-1][0] == source and exceptions == [points[-1][1].arg1],
                              f"missing or unexpected first-chance exception before {name}")
            exceptions.clear()
            points.append((name, check.Stop(*(int(x, 16) for x in fields[3:]))))
        elif line.startswith("NDX stdio "):
            fields = line.split()
            check.require(header is None and pending and points and points[-1][0] == "first_call"
                          and len(fields) == 18,
                          "unbound or incomplete first printf UCRT observation")
            numbers = [int(x, 16) for x in fields[3:]]
            stdio.append((fields[2], check.StdioStop(*numbers[:4], tuple(numbers[4:11]),
                                                     (numbers[11], numbers[12]), *numbers[13:])))
        elif line.startswith("NDX print "):
            check.require(header is None, "missing end of previous printf observation")
            fields = line.split()
            check.require(len(fields) == 12 and fields[2] in ("enter", "leave"),
                          "malformed printf observation")
            header = (fields[2], [int(x, 16) for x in fields[3:]])
            arrays, label = {}, None
        elif header is not None:
            tag, values = header
            if line == "NDX end":
                check.require(list(arrays) == ["frame", "iat", "format"], "missing printf memory")
                calls.append((tag, check.PrintCall(*values, *(bytes(x) for x in arrays.values()))))
                pending = tag == "enter"
                header, label = None, None
            elif line.startswith("NDX "):
                label = line[4:]
                check.require(label in ("frame", "iat", "format") and label not in arrays,
                              "unexpected printf memory range")
                arrays[label] = bytearray()
            elif label is not None:
                # Only consume complete debugger DWORD rows. Check every
                # printed address and length, including the last short row.
                m = re.fullmatch(r"(?:0x)?([0-9a-fA-F]+)(?::|\s)\s+((?:(?:0x)?[0-9a-fA-F]{8}\s*){1,4})", line)
                check.require(m is not None, "unreadable or incomplete printf memory")
                words = m[2].split()
                size = {"frame": check.FRAME_BYTES, "iat": check.IAT[1],
                        "format": check.FORMAT_BYTES}[label]
                start = {"frame": values[1] - check.LOCAL_BYTES,
                         "iat": values[0] - (check.PRINTF if tag == "enter" else check.PRINTF_RET)
                         + check.IAT[0], "format": values[-1]}[label]
                check.require(int(m[1], 16) == start + len(arrays[label]) and
                              len(arrays[label]) + 4 * len(words) <= size, "wrong debugger memory extent")
                arrays[label].extend(struct.pack("<" + "I" * len(words), *(int(x, 16) for x in words)))
    check.require(header is None and not pending, "unterminated printf observation")
    return points, calls, stdio


def wine_path(name: str, prefix: Path) -> Path:
    path = PureWindowsPath(name.replace("\\\\", "\\"))
    check.require(path.is_absolute(), "Wine reported a relative module path")
    parts = list(path.parts[1:])
    if path.drive.upper() == "Z:":
        root = Path("/")
    elif path.drive.upper() == "C:":
        root = prefix / "drive_c"
        if [p.lower() for p in parts[:2]] == ["windows", "system32"]:
            parts[1] = "syswow64"  # The observed process is PE32 under WoW64.
    else:
        raise ValueError(f"unsupported Wine module drive {path.drive}")
    for part in parts:
        candidate = root / part
        if not candidate.exists():
            matches = [p for p in root.iterdir() if p.name.casefold() == part.casefold()]
            check.require(len(matches) == 1, f"cannot identify the loaded module {name}")
            candidate = matches[0]
        root = candidate
    return root.resolve(strict=True)


def loaded_modules(log: str, image: Path, windows: bool, prefix: Path) -> dict[str, check.Module]:
    names = {image.name.lower(), "ucrtbase.dll", "vcruntime140.dll", "kernel32.dll", "kernelbase.dll"}
    rows = []
    if windows:
        blocks = re.findall(r"^NDX modules\s*$\n(.*?)^NDX modules_end\s*$", log, re.M | re.S)
        check.require(len(blocks) == 1, "missing CDB module inventory")
        for line in blocks[0].splitlines():
            m = re.fullmatch(r"\s*([a-f0-9]+)\s+[a-f0-9]+\s+(?:\S+\s+)?([A-Z]:\\.+?)\s*", line, re.I)
            if m and PureWindowsPath(m[2]).name.lower() in names:
                rows.append((Path(m[2]), int(m[1], 16)))
    else:
        for _, name, base, kind in WINE_LOAD.findall(log):
            key = PureWindowsPath(name).name.lower()
            if key not in names or int(base, 16) > check.MASK:
                continue
            if key in ("ucrtbase.dll", "vcruntime140.dll"):
                check.require(kind == "native", f"{key} must use the selected native Windows provider")
            rows.append((wine_path(name, prefix), int(base, 16)))
    modules = {}
    for path, base in rows:
        key = path.name.lower()
        check.require(key not in modules, f"ambiguous loaded module {key}")
        modules[key] = check.Module.load(base, path)
    check.require(set(modules) == names, "incomplete loaded Windows module inventory")
    check.require(modules[image.name.lower()].digest == check.IMAGE_SHA256, "different loaded fixture")
    return modules


def verify(image: Path, ucrt: Path, wine: Path | None, debugger: Path | None,
           timeout: float, debug_log: Path | None = None) -> dict:
    check.require(math.isfinite(timeout) and timeout > 0, "timeout must be positive and finite")
    image = image.resolve(strict=True)
    sites = check.formats(image)
    expected = check.file_hash(ucrt)
    deadline = time.monotonic() + timeout
    windows = os.name == "nt"
    env = os.environ.copy()
    prefix = Path(env.get("WINEPREFIX", Path.home() / ".wine")).resolve()
    with tempfile.TemporaryDirectory(prefix="xcpt4-runtime-") as temp:
        directory = Path(temp)
        program_out = directory / "program.out"
        trace = debug_log.resolve() if debug_log else directory / "debugger.log"
        if windows:
            check.require(wine is None, "a Wine executable cannot be used on Windows")
            script = directory / "trace.txt"
            script.write_text(cdb_script(directory), encoding="ascii")
            kits = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"))
            cdb = debugger or kits / "Windows Kits/10/Debuggers/x86/cdb.exe"
            # Keep the fixture's own stdout and exit code even when CDB itself
            # succeeds. Attach only to the child we have just created suspended.
            with program_out.open("wb") as program, trace.open("xb") as log_file:
                child = subprocess.Popen([str(image)], cwd=image.parent, env=env,
                                         stdin=subprocess.DEVNULL, stdout=program,
                                         stderr=subprocess.STDOUT, creationflags=0x00000004)
                try:
                    args = [str(cdb), "-hd", "-y", str(directory), "-cf", str(script),
                            "-pb", "-pr", "-p", str(child.pid)]
                    run = subprocess.run(args, cwd=directory, env=env, stdin=subprocess.DEVNULL,
                                         stdout=log_file, stderr=subprocess.STDOUT, timeout=timeout)
                    status = (child.wait(timeout=max(0, deadline - time.monotonic()))
                              if run.returncode == 0 else run.returncode)
                finally:
                    if child.poll() is None:
                        child.kill()
                    child.wait()
        else:
            check.require(wine is not None, "select the WoW64 Wine ELF launcher with --wine")
            env.update(WINEARCH="win64", WINEDLLOVERRIDES="ucrtbase,vcruntime140=n,b",
                       WINEDEBUG="+loaddll,+seh", DEBUGINFOD_URLS="",
                       NEVERD_XCPT4_IMAGE=str(image))
            script = directory / "trace.gdb"
            # The inferior command uses only a quoted environment variable.
            # Shell redirection keeps the fixture output apart from GDB.
            script.write_text(gdb_script(), encoding="ascii")
            args = [str(debugger or shutil.which("gdb") or "gdb"), "--nx", "--batch",
                    "-x", str(script), "--args", str(wine)]
            with trace.open("xb") as log_file:
                run = subprocess.run(args, cwd=directory, env=env, stdin=subprocess.DEVNULL,
                                     stdout=log_file, stderr=subprocess.STDOUT, timeout=timeout)
            status = 0 if re.search(rb"^NDX exit 0\r?$", trace.read_bytes(), re.M) else 1
        log = trace.read_text(errors="replace")
        check.require(run.returncode == 0 and status == 0, f"xcpt4 debugger exited {run.returncode}, program exited {status}: " + log[-400:])
        output = program_out.read_text(errors="replace")
    observed = thread_observations(log, image.name, windows)
    points, calls, stdio = read_observations(observed)
    modules = loaded_modules(observed, image, windows, prefix)
    check.require(modules["ucrtbase.dll"].digest == expected == check.file_hash(ucrt),
                  "the loaded UCRT differs from the selected file")
    base = modules[image.name.lower()].base
    targets = {slot: check.export_target(modules, *key) for slot, key in check.IMPORTS.items()}
    proof = check.check_points(points, base, targets)
    printf = check.check_calls(calls, sites, base, points[0][1].bp, targets)
    returned = dict(points)["first_return"]
    _, literal = sites[calls[0][1].return_pc - base]
    formatter = check.check_stdio(stdio, base, targets, points[0][1], returned, literal, output)
    previous_chain = struct.unpack_from("<I", calls[0][1].frame, check.LOCAL_BYTES - 16)[0]
    caller_bp, caller_pc = struct.unpack_from("<II", calls[0][1].frame, check.LOCAL_BYTES)
    check.require((points[-1][1].chain, points[-1][1].bp, points[-1][1].arg0)
                  == (previous_chain, caller_bp, caller_pc),
                  "main returned with a different exception chain or caller frame")
    cases = check_runtime({"stdout": output, "stderr": log, "exit_code": status}, pe32=True)
    check.require(all(check.file_hash(m.path) == m.digest for m in modules.values()),
                  "a provider changed during qualification")
    return {"scope": "observed PE32 process", "image": check.IMAGE_SHA256, "cases": cases,
            "providers": {k: v.digest for k, v in modules.items() if k.endswith(".dll")},
            "registration": proof, "printf": printf, "first_printf_ucrt": formatter}
