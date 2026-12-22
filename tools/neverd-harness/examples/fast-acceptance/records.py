"""An unchanged in-tree struct-return, linked-list and bit-field fixture.

The target of this differential is the *caller*. The second result comes
from one ABI dependency, as in fast_text_check --run. The rewritten CPU
gets just that leaf's instructions, never the original caller or consumers.
"""

from hashlib import sha256
from pathlib import Path
import random
import struct
import tempfile

from elftools.elf.elffile import ELFFile
import unicorn as uc

import machine
from machine import DATA, PAGE, TRIALS, Fixture, Rejected, require

SUBJECTS = ("flags_walk", "flags_sum", "flags_mode")
LEAF = "flags_make"
MASK = (1 << 32) - 1
DECLARATIONS = """
typedef struct { uint64_t next, value_and_flags; } pair_t;
typedef pair_t (*make_t)(int32_t, uint32_t);
static uint64_t second_;
uint64_t second_result_(void) { return second_; }
"""


def build_fixture(tools, path, root, arch, opt, options=()):
    # The source also contains unrelated slot tests. Only retain the
    # functions reachable from the unmodified record caller.
    return machine.build(
        tools,
        path,
        root,
        arch,
        "flags_walk",
        opt,
        compile_flags=(*options, "-ffunction-sections", "-fdata-sections"),
        link_flags=("--gc-sections",),
    )


def counts(n):
    return dict(
        types=n,
        listings=2 * n,
        functions=n * len(SUBJECTS),
        machine=n * len(SUBJECTS) * TRIALS,
        calls=n * 3 * TRIALS,
    )


def inputs(name, seed, arch):
    """Non-overflowing source-level oracle, independent of both executions."""
    rng = random.Random(seed)
    limits = (0, 1, 2, -1, 31, 81, 40000, -80000)

    def integer(x):
        # RV64 sign-extends a 32-bit argument to XLEN.
        return x & ((1 << 64) - 1 if arch == "riscv64" else MASK)

    for i in range(TRIALS):
        x = limits[i] if i < len(limits) else rng.randint(-5000000, 5000000)
        data = bytearray(rng.randbytes(PAGE))
        calls = []
        if name == "flags_walk":
            args = [integer(x), 0, 0]
            # Each of the three records contributes x+j+j to the first
            # sum, the last two to the second, and the last value plus mode.
            result = 6 * x + 15
            calls = [((x + j) & MASK, j) for j in range(3)]
        elif name == "flags_sum":
            count = i % 16
            args = [DATA + 128 if count else 0, 0, 0]
            result = 0
            for j in range(count):
                offset = 128 + 16 * j
                link = DATA + offset + 16 if j + 1 < count else 0
                value, flags = rng.randint(-50000, 50000), rng.randrange(256)
                struct.pack_into("<QiB", data, offset, link, value, flags)
                result += value + (flags & 7)
        else:
            mode = i % 32
            args = [0, (x & MASK) | ((mode * 8 + i % 8) << 32), 0]
            result = x + mode
        yield args, bytes(data), result & MASK, calls


def leaf_bytes(image, pc, functions):
    with image.open("rb") as stream:
        elf = ELFFile(stream)
        text = elf.get_section_by_name(".text")
        (symbol,) = elf.get_section_by_name(".symtab").get_symbol_by_name(LEAF)
        size = symbol["st_size"]
        offset = pc - text["sh_addr"]
        require(
            symbol["st_value"] == pc
            and 0 < size <= PAGE
            and 0 <= offset <= text["sh_size"] - size
            and not any(pc < addr < pc + size for addr in functions),
            "Expected a disjoint leaf inside .text.",
        )
        return text.data()[offset : offset + size]


def trace(fixture, pc):
    calls = []

    def visit(cpu, address, size, user):
        calls.append(tuple(cpu.reg_read(reg) & MASK for reg in fixture.abi.args[:2]))

    fixture.cpu.hook_add(uc.UC_HOOK_CODE, visit, begin=pc, end=pc)
    return calls


def compare(tools, image, source, arch, expected, seed):
    original = Fixture(image, arch)
    symbols = {name: pc for pc, name in original.functions.items()}
    require(
        sorted(original.functions) == expected
        and sorted(original.functions.values()) == sorted((*SUBJECTS, LEAF)),
        "Expected all four record functions.",
    )
    leaf = symbols[LEAF]
    body = leaf_bytes(image, leaf, original.functions)
    cases = f"""
    case {leaf}ULL: {{
        pair_t pair = ((make_t)(uintptr_t)pc)((int32_t)slots[0], (uint32_t)slots[1]);
        second_ = pair.value_and_flags;
        result = pair.next;
        has_result_ = 1;
        break;
    }}
"""
    dispatch = machine.adapter(
        [symbols[name] for name in SUBJECTS],
        original.abi,
        declarations=DECLARATIONS,
        cases=cases,
    )
    with tempfile.TemporaryDirectory(prefix="nd-records-") as tmp:
        binary = machine.build(
            tools,
            source + dispatch,
            Path(tmp),
            arch,
            "nd_entry",
            "O2",
            link_flags=("--image-base=0x500000",),
        )
        rewritten = Fixture(binary, arch)
        digest = sha256(binary.read_bytes()).hexdigest()
    (entry,) = [pc for pc, name in rewritten.functions.items() if name == "nd_entry"]
    start, end = leaf // PAGE * PAGE, (leaf + len(body) + PAGE - 1) // PAGE * PAGE
    rewritten.cpu.mem_map(start, end - start, uc.UC_PROT_READ | uc.UC_PROT_EXEC)
    rewritten.cpu.mem_write(leaf, body)
    reference_calls = trace(original, leaf)
    actual_calls = trace(rewritten, leaf)
    calls = pairs = 0
    for name in SUBJECTS:
        pc = symbols[name]
        for i, (args, data, oracle, visits) in enumerate(inputs(name, seed, arch)):
            context = f"machine {arch} {name} trial={i} seed={seed} inputs={args}"
            reference_calls.clear()
            actual_calls.clear()
            ref, before = original.run(pc, args, data)
            require(
                (ref & MASK) == oracle and before == data and reference_calls == visits,
                f"{context}: original disagrees with the source oracle.",
            )
            try:
                actual, after = rewritten.run(entry, [pc, *args], data)
            except Rejected as exc:
                raise Rejected(f"{context}: {exc}") from None
            require(
                (actual & MASK) == oracle
                and after == before
                and actual_calls == visits,
                f"{context}: expected={oracle:#x}, actual={actual & MASK:#x}, "
                f"memory_equal={after == before}, {LEAF} expected {visits}, got {actual_calls[:4]}",
            )
            calls += len(visits)
            pairs += 1
    return dict(
        arch=arch,
        functions=len(SUBJECTS),
        pairs=pairs,
        calls=calls,
        candidate_sha256=digest,
        leaf_sha256=sha256(body).hexdigest(),
    )
