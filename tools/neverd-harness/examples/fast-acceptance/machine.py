"""Finite differential checks for the three-argument, freestanding Fast fixtures.

Both sides run target instructions. Never dlopen an image or run it on the host.
Only the generated static test programs, not arbitrary ELF files, are supported.
"""

from dataclasses import dataclass
from hashlib import sha256
from pathlib import Path
import random
import struct
import subprocess
import tempfile

from elftools.elf.elffile import ELFFile
import unicorn as uc
from unicorn import arm64_const as arm, riscv_const as rv, x86_const as x86


class Rejected(ValueError):
    """The first reproducible reason to send the item back to its owner."""


def require(ok, message):
    if not ok:
        raise Rejected(message)


@dataclass(frozen=True)
class Target:
    machine: str
    arch: int
    mode: int
    args: tuple
    result: int
    pc: int
    sp: int
    link: int | None
    slots: int
    doubles: tuple = ()


TARGETS = {
    "x86_64": Target(
        "EM_X86_64",
        uc.UC_ARCH_X86,
        uc.UC_MODE_64,
        (
            x86.UC_X86_REG_RDI,
            x86.UC_X86_REG_RSI,
            x86.UC_X86_REG_RDX,
            x86.UC_X86_REG_RCX,
        ),
        x86.UC_X86_REG_RAX,
        x86.UC_X86_REG_RIP,
        x86.UC_X86_REG_RSP,
        None,
        6,
        (x86.UC_X86_REG_XMM0, x86.UC_X86_REG_XMM1),
    ),
    "aarch64": Target(
        "EM_AARCH64",
        uc.UC_ARCH_ARM64,
        uc.UC_MODE_ARM,
        (
            arm.UC_ARM64_REG_X0,
            arm.UC_ARM64_REG_X1,
            arm.UC_ARM64_REG_X2,
            arm.UC_ARM64_REG_X3,
        ),
        arm.UC_ARM64_REG_X0,
        arm.UC_ARM64_REG_PC,
        arm.UC_ARM64_REG_SP,
        arm.UC_ARM64_REG_LR,
        9,
        (arm.UC_ARM64_REG_Q0, arm.UC_ARM64_REG_Q1),
    ),
    "riscv64": Target(
        "EM_RISCV",
        uc.UC_ARCH_RISCV,
        uc.UC_MODE_RISCV64,
        (
            rv.UC_RISCV_REG_A0,
            rv.UC_RISCV_REG_A1,
            rv.UC_RISCV_REG_A2,
            rv.UC_RISCV_REG_A3,
        ),
        rv.UC_RISCV_REG_A0,
        rv.UC_RISCV_REG_PC,
        rv.UC_RISCV_REG_SP,
        rv.UC_RISCV_REG_RA,
        8,
    ),
}

# Row inputs above 4 GiB also expose accidentally truncated pointers.
PAGE = 4096
DATA = 0x112340000
STACK = 0x70000000
STACK_SIZE = 65536
STOP = 0x71000000
TRIALS = 32
STRICT = [
    "-Werror=int-conversion",
    "-Werror=incompatible-pointer-types",
    "-Werror=pointer-to-int-cast",
    "-Werror=int-to-pointer-cast",
]


def flags(arch):
    options = [
        "-target",
        arch + "-unknown-linux-gnu",
        "-std=gnu2x",
        "-ffreestanding",
        "-fno-builtin",
        "-fno-pic",
        "-fno-stack-protector",
        "-fno-unwind-tables",
        "-fno-asynchronous-unwind-tables",
        "-fno-vectorize",
        "-fno-slp-vectorize",
        "-fno-jump-tables",
    ]
    if arch == "riscv64":
        options += ["-march=rv64im", "-mabi=lp64"]
    return options


def command(args, root, *, timeout=30):
    run = subprocess.run(
        args,
        cwd=root,
        capture_output=True,
        text=True,
        stdin=subprocess.DEVNULL,
        timeout=timeout,
    )
    if run.returncode:
        lines = run.stderr.splitlines()
        line = next((i for i, s in enumerate(lines) if "error:" in s), 0)
        raise Rejected(
            Path(args[0]).name + ": " + "\n".join(lines[line : line + 2])[:400]
        )
    return run.stdout


def build(tools, source, root, arch, entry, opt, *, compile_flags=(), link_flags=()):
    # A Path names a trusted in-tree source. Otherwise compile the generated C.
    if not isinstance(source, Path):
        (root / "program.c").write_text(source)
        source = "program.c"
    command(
        [
            tools["cc"],
            *flags(arch),
            *STRICT,
            *compile_flags,
            "-fwrapv",
            "-fno-strict-aliasing",
            "-" + opt,
            "-c",
            str(source),
            "-o",
            "program.o",
        ],
        root,
    )
    command(
        [
            tools["ld"],
            "-static",
            *link_flags,
            "--entry",
            entry,
            "program.o",
            "-o",
            "program.elf",
        ],
        root,
    )
    return root / "program.elf"


# Frame initialization can lower to an out-of-line memset even for a leaf.
RUNTIME = """
uint64_t BASE_;
int has_result_, wide_result_;
void *memset(void *p, int c, __SIZE_TYPE__ size) {
    unsigned char *out = p;
    for (__SIZE_TYPE__ i = 0; i < size; ++i) out[i] = (unsigned char)c;
    return p;
}
"""


def adapter(entries, target, *, declarations="", cases=""):
    # Nested calls stay on the rewritten side unless the fixture explicitly
    # binds a sibling at an ABI boundary (see records.py).
    arguments = ", ".join(f"slots[{i}]" for i in range(target.slots))
    dispatch = "\n".join(
        f"    case {pc}ULL: result = def_{pc:x}({arguments}, zeros); break;"
        for pc in entries
    )
    return (
        declarations
        + RUNTIME
        + """
uint64_t call_machine_(uint64_t pc, uint64_t *slots) {
    const uint64_t zeros[8] = {0};
    int saved = has_result_;
    has_result_ = 0;
    uint64_t result;
    switch (pc) {
"""
        + cases
        + dispatch
        + """
    default: __builtin_trap();
    }
    if (!has_result_) __builtin_trap();
    has_result_ = saved;
    return result;
}
uint64_t nd_entry(uint64_t pc, uint64_t a, uint64_t b, uint64_t c) {
    uint64_t slots[16] = {a, b, c};
    return call_machine_(pc, slots);
}
"""
    )


class Fixture:
    """Map only static compiler output; restore CPU and all writable bytes per trial."""

    def __init__(self, path, arch):
        self.abi = abi = TARGETS[arch]
        self.cpu = cpu = uc.Uc(abi.arch, abi.mode)
        self.writable = []
        with path.open("rb") as stream:
            elf = ELFFile(stream)
            require(
                elf["e_type"] == "ET_EXEC"
                and elf["e_machine"] == abi.machine
                and elf.elfclass == 64
                and elf.little_endian,
                "Wrong fixture ABI.",
            )
            text = elf.get_section_by_name(".text")
            symbols = elf.get_section_by_name(".symtab")
            require(text and symbols, "Fixture needs text and function symbols.")
            self.functions = {}
            for s in symbols.iter_symbols():
                if s["st_info"]["type"] != "STT_FUNC":
                    continue
                addr = s["st_value"]
                require(
                    text["sh_addr"] <= addr < text["sh_addr"] + text["sh_size"]
                    and addr not in self.functions
                    and s.name,
                    "Missing, aliased or undefined function.",
                )
                self.functions[addr] = s.name
            require(self.functions, "No function to compare.")
            for seg in elf.iter_segments():
                require(
                    seg["p_type"] not in ("PT_INTERP", "PT_DYNAMIC"),
                    "This gate requires freestanding fixtures.",
                )
                if seg["p_type"] != "PT_LOAD" or not seg["p_memsz"]:
                    continue
                addr = seg["p_vaddr"]
                start = addr // PAGE * PAGE
                end = (addr + seg["p_memsz"] + PAGE - 1) // PAGE * PAGE
                require(
                    PAGE <= start < end <= 0x800000
                    and end - start <= 64 * PAGE
                    and seg["p_flags"] in (4, 5, 6)
                    and seg["p_filesz"] <= seg["p_memsz"],
                    "Unexpected fixture segment.",
                )
                perms = {
                    4: uc.UC_PROT_READ,
                    5: uc.UC_PROT_READ | uc.UC_PROT_EXEC,
                    6: uc.UC_PROT_READ | uc.UC_PROT_WRITE,
                }[seg["p_flags"]]
                cpu.mem_map(start, end - start, perms)
                if seg["p_filesz"]:
                    cpu.mem_write(addr, seg.data())
                if perms & uc.UC_PROT_WRITE:
                    self.writable.append(
                        (start, bytes(cpu.mem_read(start, end - start)))
                    )
        cpu.mem_map(DATA, PAGE, uc.UC_PROT_READ | uc.UC_PROT_WRITE)
        cpu.mem_map(STACK, STACK_SIZE, uc.UC_PROT_READ | uc.UC_PROT_WRITE)
        # RISC-V fetches the return page before checking the stop address.
        cpu.mem_map(STOP, PAGE, uc.UC_PROT_READ | uc.UC_PROT_EXEC)
        stack = STACK + STACK_SIZE - 64
        self.return_sp = stack
        if abi.link is not None:
            cpu.reg_write(abi.link, STOP)
        else:
            stack -= 8
            cpu.mem_write(stack, struct.pack("<Q", STOP))
        cpu.reg_write(abi.sp, stack)
        if abi.machine == "EM_X86_64":
            # Round to nearest, ties to even, on both sides of the check.
            cpu.reg_write(x86.UC_X86_REG_MXCSR, 0x1F80)
        self.writable.append((STACK, bytes(cpu.mem_read(STACK, STACK_SIZE))))
        self.initial = cpu.context_save()

    def run(self, pc, args, data, *, doubles=()):
        cpu, abi = self.cpu, self.abi
        require(
            len(args) <= len(abi.args) and len(doubles) <= len(abi.doubles),
            "Unsupported fixture argument registers.",
        )
        cpu.context_restore(self.initial)
        for addr, initial in self.writable:
            cpu.mem_write(addr, initial)
        cpu.mem_write(DATA, data)
        for reg, value in zip(abi.args, args):
            cpu.reg_write(reg, value)
        for reg, value in zip(abi.doubles, doubles):
            cpu.reg_write(reg, value)
        try:
            cpu.emu_start(pc, STOP, timeout=250_000, count=150_000)
        except uc.UcError as exc:
            raise Rejected(
                f"execution fault at {cpu.reg_read(abi.pc):#x}: {exc}"
            ) from None
        require(cpu.reg_read(abi.pc) == STOP, "Execution timed out or did not return.")
        require(cpu.reg_read(abi.sp) == self.return_sp, "Stack not restored at return.")
        result = (
            cpu.reg_read(abi.doubles[0]) & ((1 << 64) - 1)
            if doubles
            else cpu.reg_read(abi.result)
        )
        return result, bytes(cpu.mem_read(DATA, PAGE))


def states(seed, row, *, replay=False):
    # The second suite must exercise more than another optimization level.
    # Change the boundary values, the payloads and the initial data pages.
    rng = random.Random(f"replay:{seed}" if replay else seed)
    if replay:
        limits = [2**n + delta for n in (8, 16, 31, 48) for delta in (-1, 0)]
    else:
        limits = [0, 1, 2**32 - 1, 2**32, 2**32 + 1, 2**63 - 1, 2**63, 2**64 - 1]
    for i in range(TRIALS):
        if i < len(limits):
            args = [limits[(i + offset) % len(limits)] for offset in (0, 3, 5)]
        else:
            args = [rng.getrandbits(64) for _ in range(3)]
        if row:
            args[0] = DATA + 64 + 8 * rng.randrange(128)
        yield args, rng.randbytes(PAGE)


def compare(tools, image, source, arch, expected, seed, *, replay=False):
    original = Fixture(image, arch)
    require(sorted(original.functions) == sorted(expected), "Incomplete ELF coverage.")
    with tempfile.TemporaryDirectory(prefix="nd-compare-") as tmp:
        binary = build(
            tools,
            source + adapter(original.functions, original.abi),
            Path(tmp),
            arch,
            "nd_entry",
            "O1" if replay else "O2",
        )
        rewritten = Fixture(binary, arch)
        digest = sha256(binary.read_bytes()).hexdigest()
    (entry,) = [pc for pc, name in rewritten.functions.items() if name == "nd_entry"]
    calls = writes = 0
    for pc, name in original.functions.items():
        inputs = states(seed ^ pc, name.startswith("row_"), replay=replay)
        for i, (args, data) in enumerate(inputs):
            context = (
                f"machine {arch} {name} trial={i} seed={seed} "
                f"inputs={','.join(hex(x) for x in args)}"
            )
            try:
                ref, before = original.run(pc, args, data)
                actual, after = rewritten.run(entry, [pc, *args], data)
            except Rejected as exc:
                raise Rejected(f"{context}: {exc}") from None
            require(
                ref == actual,
                f"{context}: return expected={ref:#x}, actual={actual:#x}",
            )
            if before != after:
                pos = next(j for j in range(PAGE) if before[j] != after[j])
                raise Rejected(
                    f"{context}: memory[{pos:#x}] expected={before[pos]:#04x}, "
                    f"actual={after[pos]:#04x}"
                )
            calls += 1
            writes += data != before
    return dict(
        arch=arch,
        functions=len(expected),
        pairs=calls,
        changed_pages=writes,
        candidate_sha256=digest,
    )
