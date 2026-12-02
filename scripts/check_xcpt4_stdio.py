"""Qualify the ordinary x86 UCRT with the pinned original xcpt4 file's print formats."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
import tempfile

from check_windows_registration_rewrite import PE32

FIXTURE = "57edc0c2dff4ea80b4a2f0a85acbd31be23238d03219d3448fec5470915a4ada"
HEADER = "ec16b3183e0b09347c7fb97139d351170fa05e5d719d3d1922556273e891bc15"
OUTPUT = "47bed700bbe01e9557c37e56f0d8ece576ddac47444429548431c15a24bfba65"
SAMPLES = (0, -17, 2147483647, -2147483648)
LOCALES = ("C", ".1252", ".932", ".936", ".949", ".950", ".UTF-8")


def prepare(fixture, build):
    data = fixture.read_bytes()
    if hashlib.sha256(data).hexdigest() != FIXTURE:
        raise ValueError("Expected the pinned original MSVC PE32 xcpt4 fixture")
    # All 207 format arguments point to consecutive, four-byte aligned
    # strings in this image's data section. Keep call-site order and repeats.
    start = PE32(data).raw(0xa000, 0xd00)
    strings = data[start:start + 0xd00]
    rows = []
    offset = decimals = 0
    expected = bytearray()
    while offset < len(strings):
        end = strings.index(0, offset)
        fmt = strings[offset:end].decode("ascii")
        integer = fmt.count("%d")
        if not fmt or fmt.count("%") != integer or integer > 1:
            raise ValueError(f"Unexpected conversion at data offset {offset}")
        parts = [fmt.replace("%d", str(v)).encode("ascii") for v in SAMPLES]
        lengths = ", ".join(str(len(part)) for part in parts)
        rows.append("  {" + json.dumps(fmt) + ", " + str(integer) + ", {" + lengths + "}}")
        expected.extend(b"".join(parts))
        decimals += integer
        offset = (end + 4) & ~3
    header = ("static const struct Shape shapes[] = {\n" + ",\n".join(rows) + "\n};\n").encode("ascii")
    if (len(rows), decimals, hashlib.sha256(header).hexdigest()) != (207, 67, HEADER):
        raise ValueError("Source formats differ from the independently checked 207 calls")
    repetitions = 64 * len(LOCALES)
    length = len(expected) * repetitions
    if length != 5692736 or hashlib.sha256(expected * repetitions).hexdigest() != OUTPUT:
        raise ValueError("Format transcript differs from the reference")
    build.mkdir(parents=True, exist_ok=True)
    (build / "formats.h").write_bytes(header)
    return {"fixture": FIXTURE, "formats_sha256": HEADER, "decimal_formats": decimals,
            "literal_formats": len(rows) - decimals, "calls": repetitions * len(rows) * len(SAMPLES),
            "locales": list(LOCALES), "option_masks": 64, "values": list(SAMPLES)}


def run_with_pipe(command, closed):
    options = dict(stdin=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=90)
    if not closed:
        return subprocess.run(command, stdout=subprocess.PIPE, **options)
    read_fd, write_fd = os.pipe()
    os.close(read_fd)
    with os.fdopen(write_fd, "wb", buffering=0) as sink:
        return subprocess.run(command, stdout=sink, **options)


def observe_pipes(fixture, executable, module):
    expected = b"Start of exception test\n"
    records = {}
    for buffered in (False, True):
        mode = "buffered" if buffered else "unbuffered"
        for closed in (False, True):
            child = run_with_pipe([str(executable), mode], closed)
            diagnostics = child.stderr.decode("mbcs").splitlines()
            if child.returncode or len(diagnostics) != 2 or Path(diagnostics[0]) != module:
                raise ValueError(f"{mode} closed={closed}: {child.returncode}, {diagnostics}")
            words = diagnostics[1].split()
            if len(words) != 7 or words[0] != "stream":
                raise ValueError(f"Unexpected UCRT observations {diagnostics}")
            count, print_error, print_errno, flushed, flush_error, flush_errno = map(int, words[1:])
            if not closed:
                if child.stdout != expected or (count, print_error, flushed, flush_error) != (len(expected), 0, 0, 0):
                    raise ValueError(f"{mode} live pipe: {diagnostics} {child.stdout!r}")
            elif buffered:
                if count != len(expected) or print_error or flushed == 0 or not flush_error:
                    raise ValueError(f"{mode} closed pipe: {diagnostics}")
            elif count >= 0 or not print_error:
                raise ValueError(f"{mode} closed pipe: {diagnostics}")
            records[mode + ("-closed" if closed else "-live")] = dict(
                printed=count, format_error=bool(print_error), format_errno=print_errno,
                flushed=flushed, flush_error=bool(flush_error), flush_errno=flush_errno)
    whole = {}
    for closed in (False, True):
        child = run_with_pipe([str(fixture.resolve())], closed)
        whole["closed" if closed else "live"] = dict(
            exit=child.returncode, stderr_bytes=len(child.stderr), stderr_sha256=hashlib.sha256(child.stderr).hexdigest())
        if not closed:
            if not child.stdout.startswith(expected[:-1]) or len(child.stdout) <= len(expected):
                raise ValueError("The original PE32 test did not reach its ordinary output")
            whole["live"].update(stdout_bytes=len(child.stdout), stdout_sha256=hashlib.sha256(child.stdout).hexdigest())
    if whole["closed"]["exit"] != whole["live"]["exit"]:
        raise ValueError(f"The original xcpt4 process exited differently on a closed pipe: {whole}")
    return {"formatter": records, "original_process": whole}


def observe(fixture, build, facts):
    executable = build / "exercise.exe"
    PE32(executable.read_bytes())
    with tempfile.TemporaryFile() as output:
        result = subprocess.run([str(executable)], stdout=output, stderr=subprocess.PIPE, timeout=90)
        length = output.tell()
        output.seek(0)
        digest = hashlib.file_digest(output, "sha256").hexdigest()
    module = Path(result.stderr.decode("mbcs").strip())
    system = Path(os.environ["SystemRoot"])
    # A 32-bit process can report System32 through WOW64 file redirection.
    if module not in (system / "System32/ucrtbase.dll", system / "SysWOW64/ucrtbase.dll"):
        raise ValueError(f"Unexpected system UCRT module {module}, process exit {result.returncode}")
    dll = (system / "SysWOW64/ucrtbase.dll").read_bytes()
    PE32(dll)
    facts["pipe_observations"] = observe_pipes(fixture, executable, module)
    facts.update(exit=result.returncode, stdout_bytes=length, stdout_sha256=digest,
                 executable_sha256=hashlib.sha256(executable.read_bytes()).hexdigest(),
                 provider=str(module), provider_sha256=hashlib.sha256(dll).hexdigest(),
                 windows=platform.version())
    print(json.dumps(facts, indent=2))
    if result.returncode or length != 5692736 or digest != OUTPUT:
        raise ValueError("Native UCRT return lengths or output differ from the reference")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fixture", type=Path)
    parser.add_argument("build", type=Path)
    parser.add_argument("--execute", action="store_true")
    args = parser.parse_args()
    report = prepare(args.fixture, args.build)
    if args.execute:
        observe(args.fixture, args.build, report)
    else:
        print(json.dumps(report))
