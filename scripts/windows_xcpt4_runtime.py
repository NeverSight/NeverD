"""Check execution of the pinned MSVC PE32 xcpt4 against its physical frame."""

from __future__ import annotations

from collections import Counter
from dataclasses import dataclass, replace
import hashlib
from pathlib import Path
import struct

if __package__:
    from .check_windows_registration_rewrite import PE32
else:
    from check_windows_registration_rewrite import PE32


IMAGE_SHA256 = "57edc0c2dff4ea80b4a2f0a85acbd31be23238d03219d3448fec5470915a4ada"
MAIN = (0x1580, 0x4586)
PRINTF = 0x45f0
PRINTF_RET = 0x462a
IAT = (0x8000, 0x108)
RAISE_SLOT = 0x8000
FORMAT_SLOT = 0x80f8
# The decoded prologue saves ordinary ESP at EBP-24 after reserving 300 bytes.
# Include the saved EBP and caller PC in the frame comparison at printf.
LOCAL_BYTES = 300
FRAME_BYTES = LOCAL_BYTES + 8
FORMAT_BYTES = 28  # The longest of the 207 original formats occupies 25 bytes.
MASK = 0xffffffff

@dataclass(frozen=True)
class ImportEntry:
    slot: int
    return_rva: int


# Each stop is the next occurrence in the same execution. The two observations
# at 0x2247 distinguish the initial capture from the nonlocal return.
POINTS = (
    ("first_call", 0x15b5), ("first_return", 0x15ba),
    ("finally_call", 0x1617), ("finally_enter", 0x161e),
    ("finally_ret", 0x162d), ("finally_after", 0x161c),
    ("before_scalar_store", 0x1669), ("scalar_begin", 0x1670),
    ("scalar_wait", 0x1679), ("before_scalar_reset", 0x167a),
    ("after_scalar_reset", 0x1681),
    ("raise_continue", 0x16f0), ("raise_continue_entry", ImportEntry(RAISE_SLOT, 0x16f6)),
    ("filter_continue", 0x1703),
    ("continued", 0x16f6), ("raise_handle", 0x176d),
    ("raise_handle_entry", ImportEntry(RAISE_SLOT, 0x1773)),
    ("filter_handle", 0x1780), ("handler_enter", 0x1781),
    ("handler_after", 0x1794), ("local_unwind", 0x1ee8),
    ("local_unwind_entry", ImportEntry(0x8060, 0x1eed)),
    ("local_unwind_after", 0x1eed), ("capture", 0x223c),
    ("capture_entry", ImportEntry(0x8058, 0x2241)),
    ("initial_return", 0x2247), ("longjmp", 0x225d),
    ("longjmp_entry", ImportEntry(0x8044, 0x2262)),
    ("nonlocal_return", 0x2247), ("resumed", 0x2264), ("main_return", 0x4585),
)

# The first printf passes its stream result and va_list through two cdecl
# wrappers. Observe the exports before either one establishes a private frame.
STDIO_POINTS = (
    ("stream_entry", ImportEntry(0x80fc, 0x460e)), ("stream_return", 0x460e),
    ("format_call", 0x45df), ("format_entry", ImportEntry(FORMAT_SLOT, 0x45e5)),
    ("format_return", 0x45e5),
)

# Eager import slots from the pinned image. The current target of each one has
# to agree with the named export in the modules loaded by this same process.
IMPORTS = {
    RAISE_SLOT: ("kernel32.dll", "RaiseException"),
    0x8044: ("vcruntime140.dll", "_longjmpex"),
    0x8058: ("vcruntime140.dll", "_setjmp3"),
    0x805c: ("vcruntime140.dll", "_seh_longjmp_unwind"),
    0x8060: ("vcruntime140.dll", "_local_unwind2"),
    0x806c: ("vcruntime140.dll", "_except_handler3"),
    FORMAT_SLOT: ("ucrtbase.dll", "__stdio_common_vfprintf"),
    0x80fc: ("ucrtbase.dll", "__acrt_iob_func"),
}


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def file_hash(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def formats(image: Path) -> dict[int, tuple[int, bytes]]:
    data = image.read_bytes()
    require(hashlib.sha256(data).hexdigest() == IMAGE_SHA256,
            "runtime checks require the original VS2019 x86 no-GS /Od xcpt4")
    pe = PE32(data)
    start = pe.raw(MAIN[0], MAIN[1] - MAIN[0])
    body = data[start:start + MAIN[1] - MAIN[0]]
    sites = {}
    for i in range(5, len(body) - 4):
        if body[i] != 0xe8:
            continue
        rva = MAIN[0] + i
        if rva + 5 + struct.unpack_from("<i", body, i + 1)[0] != PRINTF:
            continue
        require(body[i - 5] == 0x68, "xcpt4 printf lost its format push")
        fmt = struct.unpack_from("<I", body, i - 4)[0] - pe.base
        offset = pe.raw(fmt, FORMAT_BYTES)
        end = data.find(b"\0", offset, offset + FORMAT_BYTES)
        require(end != -1, "unterminated fixture format")
        sites[rva + 5] = (fmt, data[offset:end + 1])
    require(len(sites) == 207, "incomplete xcpt4 printf call inventory")
    return sites


@dataclass(frozen=True)
class Module:
    base: int
    path: Path
    digest: str
    pe: PE32

    @classmethod
    def load(cls, base: int, path: Path) -> Module:
        data = path.read_bytes()
        return cls(base, path, hashlib.sha256(data).hexdigest(), PE32(data))


def export_target(modules: dict[str, Module], library: str, name: str,
                  seen: frozenset[tuple[str, str]] = frozenset()) -> int:
    key = (library, name)
    require(library in modules and key not in seen, f"unresolved export {library}!{name}")
    module = modules[library]
    pe = module.pe
    data = pe.data
    directory, size = pe.directory(0)
    require(size >= 40, f"missing exports in {library}")
    address = pe.entry(name.encode("ascii"))
    require(address != 0, f"empty export {name}")
    if directory <= address < directory + size:
        start = pe.raw(address, 1)
        end = data.find(b"\0", start, start + directory + size - address)
        require(end > start and pe.raw(address, end - start + 1) == start,
                f"invalid forwarded export {library}!{name}")
        owner, symbol = data[start:end].decode("ascii").rsplit(".", 1)
        return export_target(modules, owner.lower() + ".dll", symbol, seen | {key})
    pe.raw(address, 1)
    require(module.base + address <= MASK, f"invalid loaded address for {name}")
    return module.base + address


@dataclass(frozen=True)
class Stop:
    pc: int
    bp: int
    sp: int
    ax: int
    saved_sp: int
    level: int
    counter: int
    chain: int
    arg0: int
    arg1: int
    arg2: int
    arg3: int
    raise_target: int
    enclosing: int | None = None
    filter: int | None = None
    handler: int | None = None


@dataclass(frozen=True)
class PrintCall:
    pc: int
    bp: int
    sp: int
    bx: int
    si: int
    di: int
    chain: int
    return_pc: int
    format_pointer: int
    frame: bytes
    iat: bytes
    format_bytes: bytes


@dataclass(frozen=True)
class StdioStop:
    pc: int
    sp: int
    bp: int
    ax: int
    stack: tuple[int, ...]
    options: tuple[int, int]
    raise_target: int
    format_target: int


def check_stdio(stops: list[tuple[str, StdioStop]], base: int, targets: dict[int, int],
                first: Stop, returned: Stop, literal: bytes, stdout: str) -> dict:
    require([name for name, _ in stops] == [name for name, _ in STDIO_POINTS],
            "missing or reordered first printf UCRT call")
    lookup, stream, call, output, done = (row for _, row in stops)
    for (name, location), (_, row) in zip(STDIO_POINTS, stops):
        target = targets[location.slot] if isinstance(location, ImportEntry) else base + location
        require(row.pc == target and len(row.stack) == 7, "incorrect first printf UCRT entry or stack")
        require(row.raise_target == targets[RAISE_SLOT], f"wrong RaiseException binding at {name}")
        require(row.format_target == targets[FORMAT_SLOT], f"wrong vfprintf binding at {name}")
        if isinstance(location, ImportEntry):
            require(row.stack[0] == base + location.return_rva, "unbound UCRT return PC")
    # The outer wrapper saves EBP and allocates two DWORDs. The inner
    # wrapper saves its caller's EBP and pushes six DWORDs for vfprintf.
    require(lookup.sp == first.sp - 36 and lookup.bp == first.sp - 8 and lookup.stack[1] == 1
            and stream.sp == lookup.sp + 4 and stream.bp == lookup.bp and stream.ax != 0,
            "first printf did not obtain the standard output stream")
    require(output.sp == first.sp - 68 and output.bp == first.sp - 40
            and output.stack[1:] == (*output.options, stream.ax, first.arg0, 0, first.sp + 4),
            "incorrect UCRT format arguments, options, stream or va_list")
    require(call.format_target == output.pc and call.sp == output.sp + 4 and call.bp == output.bp
            and call.stack[:6] == output.stack[1:] and call.options == output.options,
            "formatter CALL and UCRT entry disagree on target, frame or arguments")
    require(done.bp == output.bp and done.sp == output.sp + 4 and done.ax == returned.ax,
            "formatter result or cdecl return stack changed")
    header, nul, rest = literal.partition(b"\0")
    require(nul and not rest and header and b"%" not in header,
            "first printf needs a literal without conversions")
    # stdout has normalized newlines. The UCRT counts the source LF once.
    require(stdout.startswith(header.decode("ascii")) and done.ax == len(header),
            "first printf output or returned character count differs from the image literal")
    return {"stream_index": lookup.stack[1], "format_rva": first.arg0 - base,
            "va_list_frame_offset": output.stack[6] - first.bp,
            "options": list(output.options), "return_value": done.ax}


def check_points(points: list[tuple[str, Stop]], base: int, targets: dict[int, int]) -> dict:
    expected = [(name, targets[addr.slot] if isinstance(addr, ImportEntry) else base + addr)
                for name, addr in POINTS]
    require([(name, row.pc) for name, row in points] == expected,
            "missing, reordered or relocated xcpt4 execution stop")
    for name, row in points:
        require(row.raise_target == targets[RAISE_SLOT], f"wrong RaiseException binding at {name}")
    q = dict(points)
    first = q["first_call"]
    bp, saved = first.bp, first.saved_sp
    require(saved == bp - LOCAL_BYTES and first.sp == saved - 4 and
            first.arg0 == base + 0xa000, "invalid initial main frame")
    for name, row in points[:-1]:
        require(row.bp == bp and row.saved_sp == saved, f"lost parent frame at {name}")
        if name not in ("filter_continue", "filter_handle"):
            require(row.chain == bp - 16, f"wrong installed exception record at {name}")
    def check(name: str, **fields: int) -> None:
        for field, value in fields.items():
            require(getattr(q[name], field) == value & MASK, f"{name}: wrong {field}")
    for index, (name, addr) in enumerate(POINTS):
        if isinstance(addr, ImportEntry):
            caller = points[index - 1][1]
            check(name, sp=caller.sp - 4, arg0=base + addr.return_rva, arg1=caller.arg0,
                  arg2=caller.arg1, arg3=caller.arg2)
    check("scalar_wait", enclosing=-1, filter=base + 0x1683, handler=base + 0x1687)
    check("first_call", level=-1)
    check("first_return", sp=first.sp, arg0=first.arg0, level=-1)
    check("finally_call", sp=saved, counter=1)
    check("finally_enter", sp=saved - 4, arg0=base + 0x161c, counter=1)
    check("finally_ret", sp=saved - 4, arg0=base + 0x161c, counter=2)
    check("finally_after", sp=saved, counter=2)
    for name, level in (("before_scalar_store", -1), ("scalar_begin", 1),
                        ("scalar_wait", 1), ("before_scalar_reset", 1),
                        ("after_scalar_reset", -1)):
        check(name, sp=saved, level=level)
    for name, level in (("raise_continue", 2), ("raise_handle", 3)):
        check(name, sp=saved - 16, level=level, arg0=0xc0000095,
              arg1=0, arg2=0, arg3=0)
    check("filter_continue", ax=-1, counter=-1, level=2)
    check("continued", sp=saved, counter=-1, level=2)
    check("filter_handle", ax=1, counter=1, level=3)
    check("handler_enter", counter=1, level=-1)
    check("handler_after", sp=saved, counter=2, level=-1)
    check("local_unwind", sp=saved - 8, arg0=bp - 16, arg1=-1, counter=1, level=17)
    check("local_unwind_after", sp=saved - 8, arg0=bp - 16, arg1=-1, counter=2, level=-1)
    check("capture", sp=saved - 16, level=-1, arg0=bp - 288,
          arg1=2, arg2=base + 0x7c78, arg3=-1)
    check("initial_return", sp=saved, ax=0, counter=0, level=-1)
    check("longjmp", sp=saved - 8, arg0=bp - 288, arg1=1, counter=1)
    check("nonlocal_return", sp=saved, ax=1, counter=1, level=-1)
    check("resumed", sp=saved, ax=1, counter=1, level=-1)
    check("main_return", ax=0, sp=bp + 4, arg0=base + 0x6d51)
    return {"scalar_range_rva": [0x1670, 0x167a], "scalar_filter_rva": 0x1683,
            "scalar_handler_rva": 0x1687, "ordinary_finally": True,
            "local_unwind": True, "filter_results": [-1, 1],
            "setjmp_returns": [0, 1], "stops": len(points)}


def check_calls(events: list[tuple[str, PrintCall]], sites: dict[int, tuple[int, bytes]],
                base: int, parent: int, targets: dict[int, int]) -> dict:
    require(set(targets) == set(IMPORTS), "missing authenticated import targets")
    require(len(events) >= 2 and len(events) % 2 == 0, "incomplete printf invocation")
    counts: Counter[int] = Counter()
    for i in range(0, len(events), 2):
        enter, before = events[i]
        leave, after = events[i + 1]
        require((enter, leave) == ("enter", "leave") and
                (before.pc, after.pc) == (base + PRINTF, base + PRINTF_RET),
                "unmatched printf boundaries")
        rva = before.return_pc - base
        require(rva in sites and before.bp == parent and before.sp == parent - LOCAL_BYTES - 8
                and before.chain == parent - 16, "unbound printf caller")
        fmt, contents = sites[rva]
        require(before.format_pointer == base + fmt and before.format_bytes.startswith(contents),
                f"live format differs at RVA {rva:#x}")
        require(len(before.frame) == FRAME_BYTES and len(before.iat) == IAT[1] and
                len(before.format_bytes) == FORMAT_BYTES, "incomplete printf memory capture")
        # At RET the source wrapper has already restored ESP/EBP. The physical
        # return PC still occupies the same word as at its first instruction.
        require(after == replace(before, pc=base + PRINTF_RET),
                f"printf changed its caller frame, format or import bindings at RVA {rva:#x}")
        for slot, expected in targets.items():
            require(struct.unpack_from("<I", before.iat, slot - IAT[0])[0] == expected,
                    f"incorrect live target for {IMPORTS[slot][1]} at RVA {rva:#x}")
        counts[rva] += 1
    # On a passing run main visits each non-failure print site once in
    # instruction order. Decode that inventory independently of the trace.
    expected = sorted(rva for rva, (_, literal) in sites.items()
                      if literal != b"failed, count = %d\n\0")
    require([row.return_pc - base for _, row in events[::2]] == expected,
            "missing, repeated or reordered printf of main")
    return {"checked_returns": sum(counts.values()), "sites_in_image": len(sites),
            "observed_return_rvas": {hex(k): v for k, v in sorted(counts.items())}}
