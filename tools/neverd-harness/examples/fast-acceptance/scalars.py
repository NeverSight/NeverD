"""Scalar checks against compiled source and, where exact, an independent answer.

Use only the static, freestanding images built for this suite. A floating input
is passed as bits to the rewrite; the source uses its target's register ABI.
"""

from fractions import Fraction
from hashlib import sha256
import math
from pathlib import Path
import random
import struct
import tempfile

from elftools.elf.elffile import ELFFile
import unicorn as uc

import machine
from machine import DATA, PAGE, Fixture, Rejected, require

TRIALS = 64
MASK = (1 << 64) - 1
MIN = -(1 << 63)
MAX = (1 << 63) - 1
COMMON_MATH = ("remquo", "ceil", "round", "rint")
MATH = (*COMMON_MATH, "fdim", "fmax")
MIXED = ("sqlite3RealToI64", "sqlite3IntFloatCompare")
LOGS = ("log1p", "log10")
KERNELS = ("__sin", "__cos", "__tan", *LOGS)
SECTIONS = ("-ffunction-sections", "-fdata-sections", "-std=gnu11")


def fixtures(tools, sqlite, libc, root, *, kernels=False):
    """Compile each library once per target and link only the entry under test."""
    require(
        sha256(sqlite.read_bytes()).hexdigest()
        == "0c657666d819f261cc4007526ad57e1669de9949df7a8ea847aa284a2bf0ee52",
        "Use sqlite3.c from NeverD's pinned project database dependency.",
    )
    targets = ("x86_64", "aarch64") if kernels else ("x86_64", "aarch64", "riscv64")
    for arch in targets:
        headers = [
            "-isystem" + str(libc / "include" / target)
            for target in (arch + "-linux-musl", "generic-musl")
        ]
        # Expose the internal helpers for --entry; their bodies are unchanged.
        machine.command(
            [
                tools["cc"],
                "-target",
                arch + "-unknown-linux-musl",
                *headers,
                *SECTIONS,
                "-DSQLITE_PRIVATE=",
                "-fno-pic",
                "-fno-stack-protector",
                "-fno-unwind-tables",
                "-fno-asynchronous-unwind-tables",
                "-fno-vectorize",
                "-fno-slp-vectorize",
                "-fno-jump-tables",
                "-fwrapv",
                "-fno-strict-aliasing",
                *(["-march=rv64im", "-mabi=lp64"] if arch == "riscv64" else []),
                "-O1",
                "-c",
                str(sqlite),
                "-o",
                "sqlite.o",
            ],
            root,
            timeout=600,
        )
        sql = (
            MIXED
            if kernels
            else ("sqlite3MulInt64", "sqlite3GetVarint", "sqlite3GetVarint32")
        )
        for name in sql:
            if name == "sqlite3MulInt64" and arch == "x86_64":
                continue
            machine.command(
                [
                    tools["ld"],
                    "-static",
                    "--gc-sections",
                    "--entry",
                    name,
                    "sqlite.o",
                    "-o",
                    "program.elf",
                ],
                root,
            )
            yield arch, name, sqlite, root / "program.elf"
        musl = libc / "musl"
        includes = [
            "-isystem" + str(musl / folder)
            for folder in (
                "src/include",
                "src/internal",
                "arch/" + arch,
                "arch/generic",
            )
        ]
        math_names = {"x86_64": MATH, "aarch64": COMMON_MATH, "riscv64": ()}
        names = KERNELS if kernels else (*math_names[arch], "memccpy")
        for name in names:
            path = (
                musl
                / "src"
                / ("string" if name == "memccpy" else "math")
                / (name + ".c")
            )
            yield arch, name, path, machine.build(
                tools,
                path,
                root,
                arch,
                name,
                "O1",
                compile_flags=[*SECTIONS, *includes, *headers],
                link_flags=("--gc-sections",),
            )
    if not kernels:
        yield dispatch_fixture(tools, root)


def dispatch_fixture(tools, root):
    nd = Path(__file__).resolve().parents[4]
    path = nd / "unittests/lift/aarch64/test_jumptable_enhanced_a64.c"
    name = "jt_large_a64"
    return (
        "aarch64",
        name,
        path,
        machine.build(
            tools,
            path,
            root,
            "aarch64",
            name,
            "O1",
            compile_flags=SECTIONS,
            link_flags=("--gc-sections",),
        ),
    )


def bits(x):
    return int.from_bytes(struct.pack("<d", x), "little")


def floating(name, i, rng, page):
    if name in ("fdim", "fmax"):
        # Both orderings of signed zeros, tiny differences, both signs.
        values = (0.0, -0.0, 2**-1074, -(2**-1074), -1.5, 1.5)
        if i < len(values) ** 2:
            x, y = values[i % len(values)], values[i // len(values)]
        else:
            x, y = (
                math.ldexp(rng.uniform(-1, 1), rng.randrange(-950, 950))
                for _ in range(2)
            )
        if name == "fdim":
            answer = bits(x - y if x > y else 0.0)
        elif x == y == 0:
            # musl fmax returns -0 only when both zeros are negative.
            answer = bits(x) & bits(y)
        else:
            answer = bits(max(x, y))
        return [], [bits(x), bits(y)], answer
    # Ties in both directions, signed zeros, subnormals and nonintegral
    # values on either side of the boundary for exact integers.
    edges = (
        2.5,
        -2.5,
        -0.0,
        0.0,
        1.5,
        -1.5,
        0.5,
        -0.5,
        0.25,
        -0.375,
        1.25,
        3.75,
        -3.75,
        1.0,
        -1.0,
        5.0,
        7.0,
        -7.0,
        2**52 - 0.5,
        2**52,
        2**53,
        2**-1074,
        -(2**-1074),
        2**-1022,
        0.5 - 2**-54,
        0.5 + 2**-53,
    )
    x = (
        float(edges[i])
        if i < len(edges)
        else math.ldexp(rng.uniform(-1, 1), rng.randrange(-20, 55))
    )
    if name == "remquo":
        y = (1.0, -1.0, 2.0, 0.125, 3.5, -2.0, 2**-17, 7.0)[i % 8]
        # No intermediate rounding of the quotient, even above 2**53.
        q = round(Fraction(x) / Fraction(y))
        rem = float(Fraction(x) - q * Fraction(y))
        low = abs(q) & 0x7FFFFFFF
        struct.pack_into("<i", page, 0, -low if q < 0 else low)
        return [DATA], [bits(x), bits(y)], bits(rem if rem else math.copysign(0.0, x))
    if name == "round":
        whole = math.floor(abs(x))
        value = math.copysign(whole + (abs(x) - whole >= 0.5), x)
    else:
        value = math.ceil(x) if name == "ceil" else round(x)
    return [], [bits(x)], bits(value if value else math.copysign(0.0, x))


def varint(value):
    # Big-endian base 128 except that a ninth byte contributes eight bits.
    if value >= 1 << 56:
        return bytes(0x80 | ((value >> k) & 127) for k in range(57, 7, -7)) + bytes(
            [value & 255]
        )
    count = max(1, (value.bit_length() + 6) // 7)
    return bytes(
        ((value >> (7 * k)) & 127) | (128 if k else 0) for k in reversed(range(count))
    )


def kernel(name, i, rng):
    # Integer to binary64 comparisons and conversion results use *different*
    # ABI register banks for arguments and results. Python compares a double
    # with an integer without first rounding the integer to a double.
    if name in MIXED:
        edges = (
            MIN,
            MAX,
            0,
            1,
            -1,
            1 << 53,
            (1 << 53) + 1,
            (1 << 53) - 1,
        )
        value = edges[i % len(edges)] if i < 32 else rng.randint(MIN, MAX)
        x = float(value)
        if i % 4 == 1:
            x = math.nextafter(x, math.inf)
        elif i % 4 == 2:
            x = math.nextafter(x, -math.inf)
        elif i % 4 == 3:
            x = rng.uniform(-1024, 1024)
        if name == "sqlite3RealToI64":
            return [], [bits(x)], min(MAX, max(MIN, int(x))) & MASK, 64
        result = (value > x) - (value < x)
        return [value & MASK], [bits(x)], result & 0xFFFFFFFF, 32

    # The kernels implement a target-specific approximation, not the
    # host libm. Compare every output bit to the original machine below.
    if name in LOGS:
        edges = (
            (1.0, 2.0, 10.0, 0.125, 2.0**-1074, 2.0**-1022)
            if name == "log10"
            else (0.0, -0.0, math.nextafter(-1.0, 0.0), 2.0**-60, -0.375)
        )
        if i < len(edges):
            return [], [bits(edges[i])], None, 64
        # Exceptional returns may forward the untouched FP argument. Pass
        # raw bits so the host cannot normalize a NaN payload or its sign.
        special = (
            bits(math.inf),
            0x7FF8000000000000,
            0x7FF8000000001234,
            0xFFF8000000000001,
        )
        if i - len(edges) < len(special):
            return [], [special[i - len(edges)]], None, 64
        x = (
            math.ldexp(rng.uniform(0.5, 1), rng.randint(-1021, 1023))
            if name == "log10"
            else rng.uniform(-0.99, 10.0)
        )
        return [], [bits(x)], None, 64

    # Reduced angles only. Preserve both the large and small components
    # and the integer selector, including the reciprocal branch of __tan.
    edges = (-0.75, -0.25, 0.25, 0.75, 0.0, -0.0)
    x = edges[i] if i < len(edges) else rng.uniform(-0.78, 0.78)
    tail = math.ulp(x) * 0.25 if i % 3 else 0.0
    args = {
        "__sin": [int(tail != 0)],
        "__cos": [],
        "__tan": [int(x != 0 and i % 2)],
    }[name]
    return args, [bits(x), bits(tail)], None, 64


def states(name, seed):
    rng = random.Random(seed)
    for i in range(TRIALS):
        page = bytearray(rng.randbytes(PAGE))
        before = bytes(page)
        doubles = []
        width = 64
        if name in KERNELS or name in MIXED:
            args, doubles, result, width = kernel(name, i, rng)
        elif name in MATH:
            args, doubles, result = floating(name, i, rng, page)
        elif name == "jt_large_a64":
            x = i - 2 if i < 24 else rng.randrange(-(1 << 31), 1 << 31)
            args, width = [x & 0xFFFFFFFF], 32
            result = x * x if 0 <= x < 20 else 0xFFFFFFFF
        elif name == "sqlite3MulInt64":
            # SQLite's portable branch does not touch the cell on overflow.
            left = (3, 256, 0, 1, -1, MIN, MAX, MIN, MAX, -8, -2, -1)
            right = (1, 37, MIN, MIN, MIN, -1, 2, 1, -1, -5, MIN, -1)
            x = left[i] if i < len(left) else rng.randint(MIN, MAX)
            y = (
                right[i]
                if i < len(right)
                else rng.choice((0, -1, 1, -2, 2, 3, -49, 127))
            )
            struct.pack_into("<q", page, 0, x)
            before = bytes(page)
            args, width = [DATA, y & MASK], 32
            result = int(not MIN <= x * y <= MAX)
            if not result:
                struct.pack_into("<q", page, 0, x * y)
        elif name in ("sqlite3GetVarint", "sqlite3GetVarint32"):
            edges = (
                0,
                1,
                127,
                128,
                16383,
                16384,
                (1 << 32) - 1,
                1 << 32,
                (1 << 56) - 1,
                1 << 56,
                MASK,
            )
            v = edges[i] if i < len(edges) else rng.getrandbits(rng.randint(1, 64))
            narrow = name.endswith("32")
            # The 32-bit helper's caller handles single-byte values itself.
            if narrow and v < 128:
                v += 128
            b = varint(v)
            page[: len(b)] = b
            before = bytes(page)
            args, width, result = [DATA, DATA + 128], 8, len(b)
            if narrow:
                struct.pack_into("<I", page, 128, min(v, 0xFFFFFFFF))
            else:
                struct.pack_into("<Q", page, 128, v)
        elif name == "memccpy":
            src = 128 + i % 8
            dst = 1024 + (i if i % 2 else i // 2) % 8
            n = i if i < 16 else rng.randrange(16, 192)
            sentinel = rng.randrange(256)
            if n and i % 3:
                page[src + rng.randrange(n)] = sentinel
            before = bytes(page)
            buf = before[src : src + n]
            end = buf.find(bytes([sentinel])) + 1
            count = end or n
            page[dst : dst + count] = buf[:count]
            args, result = [DATA + dst, DATA + src, sentinel, n], (
                DATA + dst + end if end else 0
            )
        else:
            raise Rejected("Unknown scalar fixture: " + name)
        yield args, doubles, before, result, bytes(page), width


def adapter(pc, target, floating):
    # No call-through to the source ELF. The rewritten entry takes four
    # integer registers. Reserve the last two for raw floating payloads.
    inputs = ["a", "b", "0", "0"] if floating else ["a", "b", "c", "d"]
    slots = ", ".join(inputs + ["0"] * (target.slots - len(inputs)))
    floats = "c, d" if floating else "0"
    return (
        machine.RUNTIME
        + f"""
uint64_t nd_entry(uint64_t a, uint64_t b, uint64_t c, uint64_t d) {{
    const uint64_t floats[8] = {{{floats}}};
    return def_{pc:x}({slots}, floats);
}}
"""
    )


def constants(image, cpu):
    # The two programs link at different bases. Only the original read-only
    # data can be addressed by absolute references in the generated code.
    with image.open("rb") as stream:
        elf = ELFFile(stream)
        for section in elf.iter_sections():
            if (
                not (section["sh_flags"] & 2 and section["sh_size"])
                or section.name == ".text"
            ):
                continue
            start = section["sh_addr"]
            base = start // PAGE * PAGE
            size = (start - base + section["sh_size"] + PAGE - 1) // PAGE * PAGE
            require(
                section.name == ".rodata"
                and section["sh_flags"] & 5 == 0
                and PAGE <= base
                and base + size <= 0x500000,
                "Expected only static constants in scalar input.",
            )
            cpu.mem_map(base, size, uc.UC_PROT_READ)
            cpu.mem_write(start, section.data())


def compare(tools, image, source, arch, expected, seed):
    original = Fixture(image, arch)
    require(
        len(expected) == 1 and sorted(original.functions) == expected,
        "Need one scalar entry.",
    )
    pc = expected[0]
    name = original.functions[pc]
    with tempfile.TemporaryDirectory(prefix="nd-scalar-") as tmp:
        binary = machine.build(
            tools,
            source + adapter(pc, original.abi, name in MATH + KERNELS + MIXED),
            Path(tmp),
            arch,
            "nd_entry",
            "O2",
            link_flags=("--image-base=0x500000",),
        )
        rewritten = Fixture(binary, arch)
        digest = sha256(binary.read_bytes()).hexdigest()
        with binary.open("rb") as stream:
            elf = ELFFile(stream)
            entry = elf["e_entry"]
            (flag,) = elf.get_section_by_name(".symtab").get_symbol_by_name(
                "has_result_"
            )
            present = flag["st_value"]
    constants(image, rewritten.cpu)
    writes = pairs = 0
    for i, (args, floats, data, answer, page, width) in enumerate(states(name, seed)):
        label = f"{arch} {name} trial={i} seed={seed} args={args} fp={list(map(hex, floats))}"
        try:
            orig, before = original.run(pc, args, data, doubles=floats)
            if name in MIXED:
                orig = original.cpu.reg_read(original.abi.result)
            passed = (args + [0, 0])[:2] + floats if floats else args
            actual, after = rewritten.run(entry, passed, data)
        except Rejected as exc:
            raise Rejected(f"{label}: {exc}") from None
        mask = (1 << width) - 1
        if name in KERNELS:
            answer = orig & mask
        require(
            orig & mask == answer and before == page,
            label + ": original disagrees with source oracle.",
        )
        require(
            any(rewritten.cpu.mem_read(present, 4)), label + ": missing return value."
        )
        require(
            actual & mask == answer,
            f"{label}: expected {answer:#x}, got {actual & mask:#x}",
        )
        if after != page:
            pos = next(j for j in range(PAGE) if after[j] != page[j])
            raise Rejected(
                f"{label}: memory[{pos}] expected {page[pos]}, got {after[pos]}"
            )
        writes += data != before
        pairs += 1
    return dict(
        arch=arch,
        functions=1,
        pairs=pairs,
        changed_pages=writes,
        candidate_sha256=digest,
    )
