#!/usr/bin/env python3
# Adapted 2026-12-22: validate Fast records and convert pointer values in C call slots and integer copies.
"""Check the text of `neverd fast-decompile` as C and against the machine code.

    fast_text_check.py IMAGE TEXT [--work DIR] [--run] [--trials N]
                       [--emulate --unicorn-include DIR --unicorn-lib DIR]

TEXT is what `neverd fast-decompile IMAGE -o TEXT` wrote. Two checks:

1. Every function of the text is rewritten into C and compiled without
   generating code. The text is not meant to be compiled, so the rewrite
   supplies what it leaves out: declarations of registers, calls, the frame.
   What it does not supply is the text's own: a label nothing defines, a
   temporary used outside the block that defines it or defined twice, an
   unbalanced expression. Any compiler error is a defect of the text.

2. With --run, for an ELF image on an x86-64 Linux host, each function the
   rewrite covers is compiled and run beside the function's own machine
   code, mapped from the image, on the same pseudo-random arguments and
   memory. Both must fault or not fault together, write the same memory and,
   where the text returns a value, return the same, as wide as the heading
   declares the result. A function the text calls runs as machine code on
   both sides, so the check covers what the text says a call is passed, what
   it says survives the call and, where the heading of the function called
   declares a narrow result, that the caller needs no more. Functions the
   rewrite does not cover are counted by reason: floating-point and vector
   code, strings, arguments on the stack, intrinsics other than the check of
   an alignment, variadic functions.

   The machine code of an x86-64 image runs on the processor. That of any
   other machine, and of an x86-64 image with --emulate, runs in the Unicorn
   emulator: --unicorn-include names the directory that holds its
   unicorn/unicorn.h and --unicorn-lib the directory that holds its static
   libraries, as the build of the semantic tests leaves them. What the run
   knows of a machine it does not take from the route: which registers carry
   arguments and results, and how the image is relocated.

Running code of the image is confined. Imports are left unresolved, so a call
of one faults. Each child process closes every descriptor but its result
pipe and installs a seccomp filter that allows writing to that pipe, the
signal mask and return, the interval timer and exit, and under the emulator
its memory management; anything else kills it. The run check refuses to
start where the filter cannot be installed.

Exit status: 0 when the text compiles and every function run agrees, 1 on a
compiler error or a disagreement, 2 when a tool is missing or fails.
"""

from __future__ import annotations

import argparse
import collections
import os
import re
import struct
import subprocess
import sys
import tempfile

KEYWORDS = {
    "if", "else", "while", "switch", "case", "default", "break", "continue",
    "goto", "return", "do", "for", "sizeof",
}
TYPES = {
    "uint8_t", "uint16_t", "uint32_t", "uint64_t", "int8_t", "int16_t",
    "int32_t", "int64_t",
}
WIDE = re.compile(r"^u?int(\d+)_t$")
# The C type of a global the text names by its width.
ITEM_TYPES = {"byte": "uint8_t", "word": "uint16_t", "dword": "uint32_t",
              "qword": "uint64_t", "flt": "float", "dbl": "double"}


class Machine:
    """What the checks know of one architecture, apart from the route."""

    def __init__(self, name, arguments, flags=(), vector=None, wide=False,
                 relocations=None, emulator=None, result_address=None,
                 bits=64, pushed=0, temporary="v", thread=None, stack=0,
                 floats=(), float_box=0):
        self.name = name
        # The floating registers that carry arguments, in order: as the text
        # names them, and as the emulator does; and the bits a value of four
        # bytes has above it in such a register, where the machine boxes it.
        self.floats = [name for name, _ in floats]
        self.float_registers = [register for _, register in floats]
        self.float_box = float_box
        # The words of arguments a call may pass on the stack, where the
        # convention passes arguments there; the registers before them
        # carry arguments only to a function whose heading names them.
        self.stack = stack
        # The register the convention gives to the thread, where the text
        # names it as any other register.
        self.thread = thread
        # What the names of the text's own variables start with.
        self.temporary = temporary
        # The bytes a call leaves on the stack: by so much the stack pointer
        # a function starts with is off the stack's alignment.
        self.pushed = pushed
        # The width of a register and of an address.
        self.bits = bits
        self.word = "uint%d_t" % bits
        # The registers that carry integer arguments, in order, as the text
        # names them; after them the register that carries the address of
        # a result, where the convention keeps one for that.
        self.arguments = arguments + ([result_address] if result_address
                                      else [])
        self.result_address = result_address
        # Registers one bit wide.
        self.flags = set(flags)
        # Floating-point and vector registers, and whether the text names
        # one whole, wider than any C integer.
        self.vector = re.compile(vector) if vector else None
        self.wide = wide
        # ELF relocation types: relative, data slot, call slot, absolute.
        self.relocations = relocations
        # C that names the machine to the emulator; None where it has none.
        self.emulator = emulator

    def is_vector(self, name):
        return bool(self.vector and self.vector.fullmatch(name))


X86_FLAGS = ("cf", "pf", "af", "zf", "sf", "of", "df", "tf")
X86_VECTOR = r"[xyz]mm\d+(_\d+)?|st\d|mxcsr\w*"
X86_EMULATOR = r"""
#define MACHINE_ARCH UC_ARCH_X86
#define MACHINE_MODE UC_MODE_64
static const int arguments_[] = {UC_X86_REG_RDI, UC_X86_REG_RSI,
                                 UC_X86_REG_RDX, UC_X86_REG_RCX,
                                 UC_X86_REG_R8,  UC_X86_REG_R9};
#define RESULT_REGISTER UC_X86_REG_RAX
#define SECOND_REGISTER UC_X86_REG_RDX
#define FLOAT_REGISTER UC_X86_REG_XMM0
#define STACK_REGISTER UC_X86_REG_RSP
#define COUNTER_REGISTER UC_X86_REG_RIP
#define THREAD_REGISTER UC_X86_REG_FS_BASE
/* A call leaves the address it returns to on the stack. */
static void machine_setup_(void) {}
"""
X86_32_EMULATOR = r"""
#define MACHINE_ARCH UC_ARCH_X86
#define MACHINE_MODE UC_MODE_32
static const int arguments_[] = {UC_X86_REG_EAX, UC_X86_REG_EDX,
                                 UC_X86_REG_ECX};
#define RESULT_REGISTER UC_X86_REG_EAX
#define SECOND_REGISTER UC_X86_REG_EDX
#define FLOAT_REGISTER UC_X86_REG_XMM0
/* A floating result comes back in ST0, the register of the x87 stack its
   top names, of which the double it rounds to is compared. */
#define MACHINE_X87_RESULT 1
#define STACK_REGISTER UC_X86_REG_ESP
#define RESULT_IN_FIRST_ARGUMENT 1
#define COUNTER_REGISTER UC_X86_REG_EIP
/* The table of segments, where nothing else is mapped. */
#define SEGMENTS_AT 0x65000000ULL
/* One entry of it: a flat segment of the whole address space at base. */
static uint64_t segment_(uint32_t base, int code) {
  return 0xffffULL | (uint64_t)(base & 0xffffff) << 16 |
         (uint64_t)(code ? 0x9b : 0x93) << 40 | 0xfULL << 48 | 0xcULL << 52 |
         (uint64_t)(base >> 24) << 56;
}
static void machine_setup_(void) {
  /* The thread's block is reached through gs, whose base is an entry of
     the table of segments: code, data, the thread's and the stack's. */
  const uint64_t table[5] = {0, segment_(0, 1), segment_(0, 0),
                             segment_((uint32_t)thread_block_(), 0),
                             segment_(0, 0)};
  const int code = 1 << 3, data = 2 << 3, thread = 3 << 3, stack = 4 << 3;
  uc_x86_mmr where;
  uint64_t control = 0;
  memset(&where, 0, sizeof where);
  where.base = SEGMENTS_AT;
  where.limit = sizeof table - 1;
  if (uc_mem_map(uc_, SEGMENTS_AT, 0x1000, UC_PROT_READ | UC_PROT_WRITE) !=
          UC_ERR_OK ||
      uc_mem_write(uc_, SEGMENTS_AT, table, sizeof table) != UC_ERR_OK ||
      uc_reg_write(uc_, UC_X86_REG_GDTR, &where) != UC_ERR_OK ||
      uc_reg_write(uc_, UC_X86_REG_SS, &stack) != UC_ERR_OK ||
      uc_reg_write(uc_, UC_X86_REG_CS, &code) != UC_ERR_OK ||
      uc_reg_write(uc_, UC_X86_REG_DS, &data) != UC_ERR_OK ||
      uc_reg_write(uc_, UC_X86_REG_ES, &data) != UC_ERR_OK ||
      uc_reg_write(uc_, UC_X86_REG_GS, &thread) != UC_ERR_OK) {
    fprintf(stderr, "the emulator does not set up its segments\n");
    exit(2);
  }
  /* Vector instructions run rather than trap. */
  uc_reg_read(uc_, UC_X86_REG_CR0, &control);
  control = (control | 2) & ~4ULL;
  uc_reg_write(uc_, UC_X86_REG_CR0, &control);
  uc_reg_read(uc_, UC_X86_REG_CR4, &control);
  control |= 3ULL << 9;
  uc_reg_write(uc_, UC_X86_REG_CR4, &control);
}
"""
AARCH64_EMULATOR = r"""
#define MACHINE_ARCH UC_ARCH_ARM64
#define MACHINE_MODE UC_MODE_ARM
#define MACHINE_MODEL UC_CPU_ARM64_MAX
static const int arguments_[] = {UC_ARM64_REG_X0, UC_ARM64_REG_X1,
                                 UC_ARM64_REG_X2, UC_ARM64_REG_X3,
                                 UC_ARM64_REG_X4, UC_ARM64_REG_X5,
                                 UC_ARM64_REG_X6, UC_ARM64_REG_X7,
                                 UC_ARM64_REG_X8};
#define RESULT_REGISTER UC_ARM64_REG_X0
#define SECOND_REGISTER UC_ARM64_REG_X1
#define FLOAT_REGISTER UC_ARM64_REG_D0
#define STACK_REGISTER UC_ARM64_REG_SP
#define COUNTER_REGISTER UC_ARM64_REG_PC
#define THREAD_REGISTER UC_ARM64_REG_TPIDR_EL0
#define LINK_REGISTER UC_ARM64_REG_LR
/* A result comes back in the register the first argument is passed in. */
#define RESULT_IN_FIRST_ARGUMENT 1
static void machine_setup_(void) {
  /* Floating-point and vector instructions run rather than trap. */
  uint64_t control = 0;
  uc_reg_read(uc_, UC_ARM64_REG_CPACR_EL1, &control);
  control |= 3ULL << 20;
  uc_reg_write(uc_, UC_ARM64_REG_CPACR_EL1, &control);
}
"""
ARM_EMULATOR = r"""
#define MACHINE_ARCH UC_ARCH_ARM
#define MACHINE_MODE UC_MODE_ARM
static const int arguments_[] = {UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                                 UC_ARM_REG_R3};
#define RESULT_REGISTER UC_ARM_REG_R0
#define SECOND_REGISTER UC_ARM_REG_R1
#define FLOAT_REGISTER UC_ARM_REG_D0
#define STACK_REGISTER UC_ARM_REG_SP
#define COUNTER_REGISTER UC_ARM_REG_PC
#define THREAD_REGISTER UC_ARM_REG_C13_C0_3
#define LINK_REGISTER UC_ARM_REG_LR
#define RESULT_IN_FIRST_ARGUMENT 1
/* The functions of Thumb code, by their address in the image and ascending,
   as the image's symbols tell them: one is entered at its address with the
   lowest bit set. The list ends with a zero that is not part of it. */
static const uint32_t thumb_[] = {@THUMB@ 0};
extern uint64_t BASE_;
static uint64_t machine_entry_(uint64_t target) {
  const uint64_t address = target - BASE_;
  size_t low = 0, high = sizeof thumb_ / sizeof thumb_[0] - 1;
  while (low < high) {
    const size_t middle = (low + high) / 2;
    if (thumb_[middle] < address)
      low = middle + 1;
    else
      high = middle;
  }
  return low < sizeof thumb_ / sizeof thumb_[0] - 1 && thumb_[low] == address
             ? target | 1
             : target;
}
#define MACHINE_ENTRY(target) machine_entry_(target)
static void machine_setup_(void) {
  /* Floating-point and vector instructions run rather than trap. */
  uint32_t control = 0;
  uc_reg_read(uc_, UC_ARM_REG_C1_C0_2, &control);
  control |= 0xfu << 20;
  uc_reg_write(uc_, UC_ARM_REG_C1_C0_2, &control);
  control = 0x40000000;
  uc_reg_write(uc_, UC_ARM_REG_FPEXC, &control);
}
"""
MIPS_EMULATOR = r"""
#define MACHINE_ARCH UC_ARCH_MIPS
#define MACHINE_MODE (UC_MODE_MIPS@BITS@ | UC_MODE_LITTLE_ENDIAN)
static const int arguments_[] = {UC_MIPS_REG_A0, UC_MIPS_REG_A1,
                                 UC_MIPS_REG_A2, UC_MIPS_REG_A3,
                                 UC_MIPS_REG_T0, UC_MIPS_REG_T1,
                                 UC_MIPS_REG_T2, UC_MIPS_REG_T3};
#define RESULT_REGISTER UC_MIPS_REG_V0
#define SECOND_REGISTER UC_MIPS_REG_V1
#define FLOAT_REGISTER UC_MIPS_REG_F0
#define STACK_REGISTER UC_MIPS_REG_SP
#define COUNTER_REGISTER UC_MIPS_REG_PC
#define THREAD_REGISTER UC_MIPS_REG_CP0_USERLOCAL
#define LINK_REGISTER UC_MIPS_REG_RA
/* A function is called with its own address in t9. */
#define MACHINE_ENTER(target)                                                  \
  do {                                                                         \
    uint64_t entered_ = (target);                                              \
    uc_reg_write(uc_, UC_MIPS_REG_T9, &entered_);                              \
  } while (0)
/* The text leaves out the traps of an access that is not aligned and of a
   32-bit operation on a value that is no word widened with its sign. */
#define MACHINE_LEAVES_OUT_TRAPS 1
/* The global offset table: the loader moves its first entries with the
   image and binds the rest to the dynamic symbols from a given one on,
   without a relocation for either. */
#define MACHINE_MIPS_GOT 1
#if @BITS@ == 64
/* A 64-bit relocation's type is the top byte of its info, its symbol the
   low half. */
#define MACHINE_R_TYPE(info) ((unsigned)((info) >> 56))
#define MACHINE_R_SYM(info) ((unsigned)((info) & 0xffffffffu))
#endif
/* The processor runs in the kernel's mode, which maps part of the upper
   half of the address space onto the lowest half gigabyte: the image goes
   above that, so that an address up there is no memory, as on the host. */
#undef IMAGE_AT
#define IMAGE_AT 0x30000000ULL
/* The emulator's translator faults on some of the code this machine's
   exceptions lead it to: a function it faults in is counted and not
   compared, where any other machine's run is refused. */
#define MACHINE_TOLERATES_EMULATOR_FAULTS 1
#if @BITS@ == 32 && @MIPS_FR@
/* FPXX and FP64 code of 32-bit registers keep a double in one floating
   register too, on a processor whose floating unit can. */
#define MACHINE_MODEL UC_CPU_MIPS32_P5600
#endif
static void machine_setup_(void) {
  /* Floating-point instructions run rather than trap. A register is as
     wide as the machine's. */
  uint64_t status = 0;
  uc_reg_read(uc_, UC_MIPS_REG_CP0_STATUS, &status);
  status |= 1u << 29;
#if @BITS@ == 64 || @MIPS_FR@
  /* The 64-bit convention keeps a double in one floating register. */
  status |= 1u << 26;
#endif
  uc_reg_write(uc_, UC_MIPS_REG_CP0_STATUS, &status);
}
"""
POWERPC_EMULATOR = r"""
#define MACHINE_ARCH UC_ARCH_PPC
#define MACHINE_MODE (UC_MODE_PPC@BITS@ | UC_MODE_BIG_ENDIAN)
static const int arguments_[] = {UC_PPC_REG_3, UC_PPC_REG_4, UC_PPC_REG_5,
                                 UC_PPC_REG_6, UC_PPC_REG_7, UC_PPC_REG_8,
                                 UC_PPC_REG_9, UC_PPC_REG_10};
#define RESULT_REGISTER UC_PPC_REG_3
#define SECOND_REGISTER UC_PPC_REG_4
#define FLOAT_REGISTER UC_PPC_REG_FPR1
#define STACK_REGISTER UC_PPC_REG_1
#define COUNTER_REGISTER UC_PPC_REG_PC
#define LINK_REGISTER UC_PPC_REG_LR
#define RESULT_IN_FIRST_ARGUMENT 1
#if @BITS@ == 64
/* A processor whose real mode needs no hypervisor's tables. */
#define MACHINE_MODEL UC_CPU_PPC64_POWER8_V2_0
#define THREAD_REGISTER UC_PPC_REG_13
/* What belongs to the thread lies below the thread pointer, the stack
   guard 0x7010 bytes below it. */
#define MACHINE_THREAD_POINTER (THREAD_AT + 0x7810)
/* A function is called with its own address in r12; code that is entered
   past the instructions that make r2 from that, as linkage code is, finds
   the address of its module there. */
#define MACHINE_ENTER(target)                                                  \
  do {                                                                         \
    uint64_t entered_ = (target), module_ = BASE_ + @MODULE@ULL;               \
    uc_reg_write(uc_, UC_PPC_REG_12, &entered_);                               \
    uc_reg_write(uc_, UC_PPC_REG_2, &module_);                                 \
  } while (0)
/* 64-bit mode; vector instructions of both kinds. */
#define MACHINE_STATE (1ULL << 63 | 1ULL << 25 | 1ULL << 23)
#else
#define THREAD_REGISTER UC_PPC_REG_2
/* The stack guard lies 0x7008 bytes below the thread pointer. */
#define MACHINE_THREAD_POINTER (THREAD_AT + 0x7808)
#define MACHINE_STATE (1ULL << 25)
#endif
static void machine_setup_(void) {
  /* Little-endian memory and instructions; floating-point instructions
     run rather than trap. */
  const uint64_t wanted = MACHINE_STATE | 1ULL << 13 | 1ULL;
  uint64_t state = 0;
  uc_reg_read(uc_, UC_PPC_REG_MSR, &state);
  state |= wanted;
  uc_reg_write(uc_, UC_PPC_REG_MSR, &state);
  state = 0;
  uc_reg_read(uc_, UC_PPC_REG_MSR, &state);
  /* An emulator that gives another processor for the one named keeps the
     mode or the byte order from being set: nothing is run then. */
  if ((state & wanted) != wanted) {
    printf("REFUSED the emulator has no little-endian PowerPC of this width: "
           "the machine code is not run\n");
    fflush(stdout);
    exit(3);
  }
}
"""
RISCV_EMULATOR = r"""
#define MACHINE_ARCH UC_ARCH_RISCV
#define MACHINE_MODE UC_MODE_RISCV@BITS@
static const int arguments_[] = {UC_RISCV_REG_A0, UC_RISCV_REG_A1,
                                 UC_RISCV_REG_A2, UC_RISCV_REG_A3,
                                 UC_RISCV_REG_A4, UC_RISCV_REG_A5,
                                 UC_RISCV_REG_A6, UC_RISCV_REG_A7};
#define RESULT_REGISTER UC_RISCV_REG_A0
#define SECOND_REGISTER UC_RISCV_REG_A1
#define FLOAT_REGISTER UC_RISCV_REG_FA0
#define STACK_REGISTER UC_RISCV_REG_SP
#define COUNTER_REGISTER UC_RISCV_REG_PC
#define THREAD_REGISTER UC_RISCV_REG_TP
#define LINK_REGISTER UC_RISCV_REG_RA
#define RESULT_IN_FIRST_ARGUMENT 1
static void machine_setup_(void) {
  /* Floating-point instructions run rather than trap. */
  uint64_t status = 0;
  uc_reg_read(uc_, UC_RISCV_REG_MSTATUS, &status);
  status |= 3ULL << 13;
  uc_reg_write(uc_, UC_RISCV_REG_MSTATUS, &status);
}
"""
X86_64 = Machine(
    "x86-64", ["rdi", "rsi", "rdx", "rcx", "r8", "r9"], X86_FLAGS, X86_VECTOR,
    wide=True, relocations=(8, 6, 7, 1), emulator=X86_EMULATOR, pushed=8,
    floats=[("xmm%d_0" % n, "UC_X86_REG_XMM%d" % n) for n in range(8)])
# The same machine under the convention of a PE image, which is not run.
X86_64_PE = Machine("x86-64", ["rcx", "rdx", "r8", "r9"], X86_FLAGS,
                    X86_VECTOR, wide=True, pushed=8)
# Arguments go on the stack; three registers carry some to a function of
# the image whose heading names them. Relocations carry no addend.
X86_32 = Machine(
    "32-bit x86", ["eax", "edx", "ecx"], X86_FLAGS, X86_VECTOR, wide=True,
    relocations=(8, 6, 7, 1), emulator=X86_32_EMULATOR, bits=32, pushed=4,
    stack=12)
AARCH64 = Machine(
    "AArch64", ["x%d" % n for n in range(8)], (), r"q\d+(_\d+)?",
    relocations=(1027, 1025, 1026, 257), emulator=AARCH64_EMULATOR,
    result_address="x8",
    floats=[("q%d_0" % n, "UC_ARM64_REG_D%d" % n) for n in range(8)])
# A slot of data is relocated as any address is.
RISCV_FLOATS = [("fa%d_0" % n, "UC_RISCV_REG_FA%d" % n) for n in range(8)]
RISCV64 = Machine(
    "64-bit RISC-V", ["a%d" % n for n in range(8)], (), r"f[ast]\d+(_\d+)?",
    relocations=(3, 2, 5, 2), emulator=RISCV_EMULATOR, floats=RISCV_FLOATS,
    float_box=0xffffffff00000000)
RISCV32 = Machine(
    "32-bit RISC-V", ["a%d" % n for n in range(8)], (), r"f[ast]\d+(_\d+)?",
    relocations=(3, 1, 5, 1), emulator=RISCV_EMULATOR, bits=32,
    floats=RISCV_FLOATS, float_box=0xffffffff00000000)
# Relocations carry no addend; a slot of data is relocated by its own type.
# A double register is the pair of single ones from an even one on.
ARM = Machine(
    "ARM", ["r0", "r1", "r2", "r3"], ("n", "z", "c", "v"),
    r"[dsq]\d+(_\d+)?", relocations=(23, 21, 22, 2), emulator=ARM_EMULATOR,
    bits=32, floats=[("s%d_0" % (2 * n), "UC_ARM_REG_D%d" % n)
                     for n in range(8)])
# A relocation of an address carries no addend and may name a symbol; the
# slots of imports are entries of the global offset table.
MIPS32EL = Machine(
    "little-endian MIPS", ["a0", "a1", "a2", "a3"], (),
    r"[fw]\d+(_\d+)?", relocations=(3, 127, 127, 2), emulator=MIPS_EMULATOR,
    bits=32, temporary="u")
MIPS64EL = Machine(
    "little-endian MIPS", ["a%d" % n for n in range(8)], (),
    r"[fw]\d+(_\d+)?", relocations=(3, 127, 127, 18), emulator=MIPS_EMULATOR,
    temporary="u")
# The big-endian ones: their text is compiled, but not run, since it would
# read the host's memory in the wrong byte order.
MIPS32 = Machine(
    "big-endian MIPS", ["a0", "a1", "a2", "a3"], (), r"[fw]\d+(_\d+)?",
    bits=32, temporary="u")
MIPS64 = Machine(
    "big-endian MIPS", ["a%d" % n for n in range(8)], (),
    r"[fw]\d+(_\d+)?", temporary="u")
# PowerPC: the bits of the condition register are registers of their own;
# the thread has r13 with 64-bit registers and r2 with 32-bit ones. The
# big-endian ones are compiled and not run.
POWERPC_FLAGS = tuple("cr%d_%s" % (field, bit) for field in range(8)
                      for bit in ("lt", "gt", "eq", "so"))
POWERPC_ARGUMENTS = ["r%d" % n for n in range(3, 11)]
POWERPC64LE = Machine(
    "little-endian 64-bit PowerPC", POWERPC_ARGUMENTS, POWERPC_FLAGS,
    r"v\d+(_\d+)?", relocations=(22, 20, 21, 38), emulator=POWERPC_EMULATOR,
    temporary="u", thread="r13")
POWERPC64 = Machine(
    "big-endian 64-bit PowerPC", POWERPC_ARGUMENTS, POWERPC_FLAGS,
    r"v\d+(_\d+)?", temporary="u", thread="r13")
POWERPC32 = Machine(
    "big-endian 32-bit PowerPC", POWERPC_ARGUMENTS, POWERPC_FLAGS,
    r"v\d+(_\d+)?", bits=32, temporary="u", thread="r2")
POWERPC32LE = Machine(
    "little-endian 32-bit PowerPC", POWERPC_ARGUMENTS, POWERPC_FLAGS,
    r"v\d+(_\d+)?", relocations=(22, 20, 21, 1), emulator=POWERPC_EMULATOR,
    bits=32, temporary="u", thread="r2")
# By the ELF header's machine number and the width of its addresses; a
# big-endian image has a third part to its key.
MACHINES = {(62, 64): X86_64, (183, 64): AARCH64, (243, 64): RISCV64,
            (243, 32): RISCV32, (40, 32): ARM, (8, 32): MIPS32EL,
            (8, 64): MIPS64EL, (8, 32, "big-endian"): MIPS32,
            (8, 64, "big-endian"): MIPS64, (21, 64): POWERPC64LE,
            (21, 64, "big-endian"): POWERPC64,
            (20, 32, "big-endian"): POWERPC32, (20, 32): POWERPC32LE,
            (3, 32): X86_32}
TOKEN = re.compile(r"[A-Za-z_][A-Za-z_0-9$.@]*")
STRING = re.compile(r'"(?:\\.|[^"\\])*"')
# A slot of the function's own frame, and any slot. `local_18` lies 0x18
# bytes below the stack pointer the function starts with. Where the function
# keeps a frame pointer, which points one word below that, `var_10` lies 0x10
# bytes below what it points to and `var_s0` right at it.
LOCAL = r"(?:local_[0-9a-f]+|var_s?[0-9A-F]+)"
SLOT = r"(?:%s|stack_[0-9a-f]+|return_address)" % LOCAL

# Why a function is not run, in the order the reasons are tried.
REASONS = (
    "intrinsic", "special", "jump_out", "left_by_call", "stack_arguments",
    "calls_left_out", "vector", "wide", "string", "incoming",
    "odd_parameter", "variadic", "deep_frame",
)


def below_entry(name, word):
    """How far below the stack pointer the function starts with the slot the
    text calls `name` lies, with words of `word` bytes, or None for a slot
    that is none of its own frame."""
    if not re.fullmatch(LOCAL, name):
        return None
    kind, number = name.split("_")
    if kind == "local":
        return int(number, 16)
    if number.startswith("s"):
        return word - int(number[1:], 16)
    return word + int(number, 16)


# The types the text spells that no header of a library declares.
PLAIN = re.compile(r"u?int\d+_t|long double|double|float|void")


def opaque_records(params, body):
    """A heading's parameters and the lines of its body with each record of a
    library's headers they name, `FILE *rdi` or `struct stat *var_8`, and each
    pointer that has a name of its own, `HWND rcx`, as a pointer to a structure
    of which C is told nothing, so that C refuses text that moves one by the
    size of what lies there; and the tags of those structures."""
    typed = r"([A-Za-z_][\w ]*) (\**)(?:%s)"
    found = [m.groups() for m in (
        re.fullmatch(typed % r"\w+" + r"(?: /\* \w+ \*/)?", param.strip())
        for param in params.split(",")) if m]
    found += [m.groups() for m in (
        re.fullmatch("    (?!return )" + typed % LOCAL + ";", line)
        for line in body) if m]
    kinds = {kind: "record_" + kind.rpartition(" ")[2]
             for kind, stars in found if not PLAIN.fullmatch(kind)}
    if not kinds:
        return params, body, []
    text = "\n".join([params] + body)
    for kind, tag in kinds.items():
        if (kind, "") in found:
            text = re.sub(r"\b%s (?=\w)" % kind, "struct %s *" % tag, text)
            text = re.sub(r"\(%s( ?)(\**)\)" % kind,
                          r"(struct %s *\2)" % tag, text)
        else:
            text = re.sub(r"\b%s(?= \*)" % kind, "struct " + tag, text)
    params, *body = text.split("\n")
    return params, body, sorted(kinds.values())


class Function:
    """One function of the text."""

    def __init__(self, addr, name, params, body, result=""):
        self.addr = addr
        params, body, self.records = opaque_records(params, body)
        self.name = name
        # The type the heading gives the result, without any attributes.
        self.result = result
        # A parameter the function keeps in a frame slot is named as the
        # slot, with the register it arrives in after it: `uint32_t local_c
        # /* rdi */`. The rewrite takes the register as passed, like any
        # other, and stores it in the slot before the body runs; `homes`
        # has each such slot with its type and register. A pointer's stars
        # go with its type here: `uint8_t* rdi`.
        self.homes = []

        def kept(m):
            stars = m.group(2).strip()
            kind = m.group(1).strip() + (" " + stars if stars else "")
            self.homes.append((m.group(3), kind, m.group(4)))
            return "%s%s %s" % (m.group(1), stars, m.group(4))

        params = re.sub(
            r"([^,()*]*[^,()* ])(\s*\**\s*)(%s) /\* (\w+) \*/" % SLOT,
            kept, params)
        self.params = re.sub(r"\s*(\*+)\s*(?=\w+\s*(?:,|$))", r"\1 ", params)
        self.body = body
        self.called = set()
        self.facts = collections.Counter()


def parse(text):
    """The functions of the text: a `// 0x<entry>` line, a heading, a body."""
    lines = text.split("\n")
    expected = None
    if lines:
        banner = re.match(
            r"^// NeverD fast decompile: ([0-9]+) functions?, ([0-9]+) left out;",
            lines[0])
        if banner:
            expected = int(banner.group(1)) - int(banner.group(2))
            if expected < 0:
                return []
        elif lines[0].startswith("// NeverD fast decompile:"):
            return []
    funcs, seen, i = [], set(), 0
    n = len(lines)
    while i < n:
        m = re.match(r"^// 0x([0-9A-Fa-f]+)$", lines[i])
        if not m:
            i += 1
            continue
        # Once a function marker is found, any incomplete transfer invalidates
        # the entire listing rather than returning an already-parsed prefix.
        if i + 2 >= n or lines[i + 2] != "{":
            return []
        entry = int(m.group(1), 16)
        if entry in seen:
            return []
        header = lines[i + 1]
        if not header.endswith(")"):
            return []
        # The parameter list is the heading's last parenthesized group.
        depth, cut = 0, -1
        for k in range(len(header) - 1, -1, -1):
            if header[k] == ")":
                depth += 1
            elif header[k] == "(":
                depth -= 1
                if depth == 0:
                    cut = k
                    break
                if depth < 0:
                    return []
        if cut < 0:
            return []
        kind, _, name = header[:cut].rpartition(" ")
        if not name:
            return []
        j = i + 3
        while j < n and lines[j] != "}":
            # An unindented function marker means this body was truncated.
            if re.match(r"^// 0x[0-9A-Fa-f]+$", lines[j]):
                return []
            j += 1
        if j >= n:
            return []
        seen.add(entry)
        funcs.append(Function(entry, name, header[cut + 1:-1],
                              lines[i + 3:j], kind.rpartition(" ")[2]))
        i = j + 1
    if expected is not None and len(funcs) != expected:
        return []
    return funcs


def result_bytes(f, machine):
    """The bytes of the result register that hold the function's result, as
    its heading declares it, or 0 for all of them."""
    wide = WIDE.match(f.result)
    bits = int(wide.group(1)) if wide else machine.bits
    return bits // 8 if bits < machine.bits else 0


def match_paren(text, k):
    """Index of the parenthesis that closes the one at k, or -1."""
    depth = 0
    for j in range(k, len(text)):
        if text[j] == "(":
            depth += 1
        elif text[j] == ")":
            depth -= 1
            if depth == 0:
                return j
    return -1


def rewrite_calls_through_pointers(text):
    """(*X)(args) becomes CALLP_((X), args)."""
    out, i = [], 0
    while True:
        k = text.find("(*", i)
        if k < 0:
            out.append(text[i:])
            return "".join(out)
        j = match_paren(text, k)
        if 0 <= j < len(text) - 1 and text[j + 1] == "(":
            e = match_paren(text, j + 1)
            inner = rewrite_calls_through_pointers(text[k + 2:j])
            args = rewrite_calls_through_pointers(text[j + 2:e])
            out.append(text[i:k] + "CALLP_((" + inner + ")" +
                       (", " + args if args.strip() else "") + ")")
            i = e + 1
        else:
            out.append(text[i:k + 2])
            i = k + 2


def split_arguments(text):
    """The arguments of a call, cut where its commas are."""
    parts, depth, last = [], 0, 0
    for index, char in enumerate(text):
        if char in "([{":
            depth += 1
        elif char in ")]}":
            depth -= 1
        elif char == "," and depth == 0:
            parts.append(text[last:index])
            last = index + 1
    parts.append(text[last:])
    return parts


def argument_check(funcs):
    """The calls of the text that pass fewer arguments than the heading of
    the function they call has parameters, each as "caller: callee(passed
    of taken)". A function the text has no heading for, a stub or an
    import, is not counted, nor one that takes a variable number."""
    takes = {}
    for f in funcs:
        named = [p for p in split_arguments(f.params) if p.strip()]
        if not any(p.strip() == "..." for p in named):
            takes[f.name] = len(named)
    call = re.compile(r"(?<![A-Za-z_0-9$.@])([A-Za-z_][A-Za-z_0-9$.@]*)\(")
    short = []
    for f in funcs:
        body = re.sub(r"//[^\n]*", "", STRING.sub('""', "\n".join(f.body)))
        for m in call.finditer(body):
            want = takes.get(m.group(1))
            end = match_paren(body, m.end() - 1) if want is not None else -1
            if end < 0:
                continue
            passed = [a for a in split_arguments(body[m.end():end])
                      if a.strip()]
            if len(passed) < want:
                short.append("%s: %s(%d of %d)" % (
                    f.name, m.group(1), len(passed), want))
    return short


def place_arguments(body, takes, machine, registers=None):
    """Puts the arguments of each call in the registers the text says they
    are passed in. The argument after a mark is in the register the mark
    names and the ones after it in the registers that follow. The address
    of a result, passed first, is marked so or the callee's heading names
    its register first; the arguments after it start at the first
    register. Where arguments also go on the stack, registers says by
    entry how many registers each function's heading names: a call lists
    that many first and then the words on the stack, which come after
    every register in the array the call passes."""
    result = (machine.arguments.index(machine.result_address)
              if machine.result_address else None)
    starts = [m.start() for m in re.finditer(r"CALL[NP]_\(", body)]
    # Last first, so that a call inside the arguments of another is done
    # before the other.
    for start in reversed(starts):
        opened = body.index("(", start)
        closed = match_paren(body, opened)
        parts = split_arguments(body[opened + 1:closed])
        callee = re.fullmatch(r"0x([0-9a-f]+)ULL", parts[0].strip())
        takes_address = (result is not None and callee is not None and
                         body.startswith("CALLN_", start) and
                         int(callee.group(1), 16) in takes)
        placed, changed, restart = [parts[0]], False, False
        if machine.stack:
            # The registers the callee's heading names, in its order, then
            # the words on the stack.
            named = (registers or {}).get(
                int(callee.group(1), 16), []) if callee is not None and \
                body.startswith("CALLN_", start) else []
            for index, part in enumerate(parts[1:]):
                text = re.sub("^\x02\\d+\x02", "", part.strip())
                if text:
                    placed.append(" [%d] = (uint64_t)(%s)" % (
                        named[index] if index < len(named) else
                        len(machine.arguments) + index - len(named), text))
            body = body[:opened + 1] + ",".join(placed) + body[closed:]
            continue
        for index, part in enumerate(parts[1:]):
            text = part.strip()
            mark = re.match("\x02(\\d+)\x02", text)
            place = None
            if mark:
                place, text = int(mark.group(1)), text[mark.end():]
            elif index == 0 and takes_address:
                place = result
            if place is not None:
                placed.append(" [%d] = (uint64_t)(%s)" % (place, text))
                changed, restart = True, place == result
            elif restart:
                placed.append(" [0] = (uint64_t)(%s)" % text)
                restart = False
                changed = True
            elif text:
                placed.append(" (uint64_t)(%s)" % text)
                changed = True
            else:
                placed.append(part)
        if changed:
            body = body[:opened + 1] + ",".join(placed) + body[closed:]
    return body


def word_copies(body, pointers, words):
    """Add full-width casts to pointer-to-word copies and wide-narrow pointer casts."""
    copy = re.compile(
        r"^([ \t]*(?:(?:(?:const|volatile)[ \t]+)*"
        r"(word_t|u?int64_t|uintptr_t)[ \t]+)?"
        r"([A-Za-z_]\w*)[ \t]*=[ \t]*)"
        r"([A-Za-z_]\w*|&[A-Za-z_]\w*)"
        r"([ \t]*;[ \t]*\r?\n?)$"
    )
    narrow = re.compile(
        r"\([ \t]*(?:u?int(?:8|16|32)_t)[ \t]*\)[ \t]*([A-Za-z_]\w*)"
    )
    out = []
    for line in body.splitlines(True):
        m = copy.match(line)
        if m:
            prefix, kind, dest, source, ending = m.groups()
            if source in pointers and dest not in pointers and (kind or dest in words):
                out.append(prefix + "(" + (kind or "word_t") + ")" + source + ending)
                continue
        if any(q in line for q in ('"', "'", "//", "/*", "*/")):
            out.append(line)
            continue
        pieces = []
        last = 0
        for nm in narrow.finditer(line):
            ident = nm.group(1)
            if ident not in pointers:
                continue
            rest = line[nm.end(1):].lstrip(" \t")
            if rest.startswith(("[", ".", "->", "(", "++", "--")):
                continue
            pieces.append(line[last:nm.start(1)])
            pieces.append("(uintptr_t)")
            last = nm.start(1)
        if pieces:
            pieces.append(line[last:])
            out.append("".join(pieces))
        else:
            out.append(line)
    return "".join(out)


def high_product(body, start):
    if start < 12 or body[start - 12:start] != "(uint64_t)((":
        return False
    m = re.match(
        r"uint128_t\)([A-Za-z_]\w*|0x[0-9A-Fa-f]{1,16}) \* ([A-Za-z_]\w*|0x[0-9A-Fa-f]{1,16}) >> 64\)",
        body[start:]
    )
    return m is not None


def storage_type(kind, dereference):
    # A 16-byte transfer need not be aligned (e.g. MOVUPS). Keep
    # explicit machine alignment checks separate from C type alignment.
    if dereference and kind in ("uint128_t", "int128_t"):
        return "mem_" + kind
    return kind


def transform(f, names, imports, machine, import_slots, takes,
              registers=None, results=None):
    """The function as C, with f.facts and f.called filled in. `results` has
    the type of each function whose heading declares a result narrower than
    a register, by its entry."""
    argregs = machine.arguments
    # The slots a word passed on the stack is read from: right above the
    # bytes a call leaves there.
    passed = {"stack_%x" % (machine.pushed + n * machine.bits // 8)
              for n in range(machine.stack)}
    strings = []

    def stash(m):
        # An instruction written as its bytes stays the literal C wants.
        if m.string.endswith("__asm__(", 0, m.start()):
            return m.group(0)
        strings.append(m.group(0))
        return "\x01%d\x01" % (len(strings) - 1)

    body = STRING.sub(stash, "\n".join(f.body))
    # The result of a function that is jumped to is marked as such.
    body = re.sub(r"\breturn ([^;\n]+); // jumps there", "return \x03\\1;",
                  body)
    body = re.sub(r"//[^\n]*", "", body)
    # The marks that say which register an argument is passed in.
    if argregs:
        body = re.sub(
            r"/\* (%s) \*/ " % "|".join(map(re.escape, argregs)),
            lambda m: "\x02%d\x02" % argregs.index(m.group(1)), body)
    facts = f.facts
    if strings:
        facts["string"] += 1

    # The frame slots the text declares, then every slot it names. Slots
    # that overlap are one array of bytes, which the text indexes.
    slots = {}

    # A slot the text declares a pointer holds one: `uint8_t *local_10;`,
    # `void *local_10;`, `uint8_t **local_10;`, or `FILE *local_10;`.
    def declared(m):
        slots[m.group(3)] = ("uint8_t[]" if m.group(4) else m.group(1) +
                             (" " + m.group(2) if m.group(2) else ""))
        return ""

    body = re.sub(
        r"^    (u?int\d+_t|long double|double|float|void|struct record_\w+)"
        r" (\*+)?(%s)"
        r"(\[\d+\])?;$" % LOCAL, declared, body, flags=re.M)
    # The registers the text assigns, which it declares at the top of the
    # body, those of one width on a line: the rewrite declares every
    # register the body names.
    body = re.sub(
        r"^    u?int\d+_t [A-Za-z_][A-Za-z_0-9]*"
        r"(?:, [A-Za-z_][A-Za-z_0-9]*)*;$", "", body, flags=re.M)
    # The registers the text says hold floating values: those it declares,
    # and the parameters its heading gives a floating type.
    floating = {}

    def declared_floating(m):
        floating[m.group(2)] = m.group(1)
        return ""

    body = re.sub(
        r"^    (long double|double|float) ([A-Za-z_][A-Za-z_0-9]*);$",
        declared_floating, body, flags=re.M)
    float_params = {}
    raw_params = set()
    for param in f.params.split(","):
        words = param.strip().rsplit(" ", 1)
        if len(words) == 2 and words[0] in ("long double", "double", "float"):
            float_params[words[1]] = words[0]
        elif (len(words) == 2 and machine in (X86_64, AARCH64) and
              words[0] in ("uint64_t", "int64_t")):
            # A scalar can arrive as raw bits in a floating argument slot.
            raw_params.add(words[1])
    floating.update(float_params)
    # A call's floating result, read as the variable it is given to: a long
    # double as the double the harness has of it.
    reader = {"long double": "double", "double": "double", "float": "float"}
    body = re.sub(
        r"\b(long double|double|float) ([A-Za-z_][A-Za-z_0-9]*) = "
        r"__float_result\(\);",
        lambda m: "%s %s = %s_of_(float_result_());" % (
            m.group(1), m.group(2), reader[m.group(1)]), body)
    body = re.sub(
        r"\b([A-Za-z_][A-Za-z_0-9]*) = __float_result\(\);",
        lambda m: "%s = %s_of_(float_result_());" % (
            m.group(1), reader[floating[m.group(1)]])
        if m.group(1) in floating else m.group(0), body)
    # The slot a parameter is kept in holds it from the start.
    stores = []
    for name, kind, reg in f.homes:
        slots[name] = kind
        stores.append("    %s = (%s)%s;" % (name, kind, reg))
    body = "\n".join(stores + [body]) if stores else body
    # A word passed on the stack is as wide as a register.
    for name in re.findall(r"\b%s\b" % SLOT, body):
        slots.setdefault(name, "word_t" if name in passed else "uint8_t")
    # A frame slot's address is the pointer C takes: the text computes on
    # it as C does.
    body = re.sub(r"&g_([0-9a-f]+)\b", r"AT_(0x\1ULL)", body)
    body = rewrite_calls_through_pointers(body)
    if "goto *" in body:
        facts["special"] += 1
        body = re.sub(r"goto \*([^;]+);", r"goto *(void *)(\1);", body)

    # Code that runs on into the stub of an import goes to the import.
    def runs_into(m):
        if m.group(1) == "__stack_chk_fail":
            return "return GUARD_BROKEN_();"
        if m.group(1) in imports and m.group(1) not in names:
            return "return IMPORT_();"
        return m.group(0)

    body = re.sub(r"\bgoto ([A-Za-z_][A-Za-z_0-9]*);", runs_into, body)

    regs = set()
    pieces, last = [], 0
    for m in TOKEN.finditer(body):
        tok = m.group(0)
        pieces.append(body[last:m.start()])
        last = m.end()
        after = body[m.end():m.end() + 1]
        before = body[max(0, m.start() - 1):m.start()]
        if before.isdigit():
            pieces.append(tok)      # the rest of a number
            continue
        if tok in KEYWORDS or tok in TYPES or tok in f.records or tok in (
                "BASE_", "AT_", "CALLP_", "ULL", "void", "word_t",
                "uintptr_t", "long", "double", "float", "struct"):
            pieces.append(tok)
            continue
        if tok in floating:
            pieces.append(tok)
            continue
        if WIDE.match(tok):
            # The high word of a full 64-bit product has an exact C
            # intermediate. Keep the multiplication and shift intact.
            if not (machine.bits == 64 and tok == "uint128_t" and
                    high_product(body, m.start())):
                facts["wide"] += 1
            access = (body[max(0, m.start() - 2):m.start()] == "*(" and
                      body.startswith(" *)", m.end()))
            pieces.append(storage_type(tok, access))
            continue
        if tok in slots:
            if below_entry(tok, 0) is None and tok not in passed:
                facts["incoming"] += 1
            pieces.append(tok)
            continue
        if re.fullmatch(r"%s\d+|L_[0-9a-fA-F]+" % machine.temporary, tok):
            pieces.append(tok)
            continue
        # The slot the loader binds to an import, and what the slot holds:
        # the import's address.
        if before == "&" and after != "(":
            slot = (import_slots.get(tok[6:]) if tok.startswith("__imp_")
                    else None)
            if slot is not None:
                pieces[-1] = pieces[-1][:-1]
                pieces.append("AT_(0x%xULL)" % slot)
                continue
            if tok in import_slots:
                pieces[-1] = pieces[-1][:-1]
                pieces.append("(*(word_t *)(BASE_ + 0x%xULL))" %
                              import_slots[tok])
                continue
            # A function of the image, as what a slot bound to its name
            # holds: its address.
            own = re.fullmatch(r"sub_([0-9A-Fa-f]+)", tok)
            if tok in names or own:
                pieces[-1] = pieces[-1][:-1]
                pieces.append("AT_(0x%xULL)" % (
                    names[tok] if tok in names else int(own.group(1), 16)))
                continue
        sub = re.fullmatch(r"sub_([0-9A-Fa-f]+)", tok)
        if tok in names or sub:
            addr = names[tok] if tok in names else int(sub.group(1), 16)
            pieces.append(("CALL_(0x%xULL)" if after == "("
                           else "AT_(0x%xULL)") % addr)
            continue
        if re.fullmatch(r"g_[0-9a-f]+", tok):
            pieces.append("(*(word_t *)(BASE_ + 0x%sULL))" % tok[2:])
            continue
        # A global read or written whole, named by its width.
        item = re.fullmatch(r"(byte|word|dword|qword|flt|dbl)_([0-9A-F]+)", tok)
        if item:
            pieces.append("(*(%s *)(BASE_ + 0x%sULL))" % (
                ITEM_TYPES[item.group(1)], item.group(2)))
            continue
        clean = re.sub(r"[^A-Za-z0-9_]", "_", tok)
        if after == "(":
            if clean == "__left_by_call":
                facts["left_by_call"] += 1
            elif clean in ("__second_result", "__float_result",
                           "__neverd_require_aligned", "__int_carry8",
                           "__int_sovf8", "__int_sbor8", "float_result_",
                           "double_of_", "float_of_") or \
                    re.fullmatch(r"__builtin_(bit_cast|(fabs|copysign|"
                                 r"floor|ceil|round|roundeven|trunc|sqrt|fma|"
                                 r"fmin|fmax|inf|nan)[fl]?|isnan)", clean) or \
                    re.fullmatch(r"__float_(min|max)(32|64)", clean) or \
                    re.fullmatch(r"__(saturate|indefinite)_u?int(8|16|32|64)",
                                 clean) or \
                    (clean in PACKED and tok not in imports):
                # The compiler's own functions, and those of the prelude.
                pass
            elif (tok == "__lzcount32" and
                  tok not in imports and
                  (machine in (X86_64, AARCH64))):
                clean = "lzcount32_"
            elif tok == "__stack_chk_fail":
                clean = "GUARD_BROKEN_"
            elif clean.startswith("_") and tok not in imports:
                facts["intrinsic"] += 1
                f.called.add(clean)
            else:
                clean = "IMPORT_"
            if clean in ("__builtin_sqrt", "__builtin_sqrtf"):
                clean = clean[len("__builtin_"):] + "_"
            pieces.append(clean)
            continue
        if clean in ("__fs_base", "__gs_base"):
            pass
        elif clean.startswith("__"):
            facts["special"] += 1
            f.called.add("=" + clean)
        elif machine.is_vector(clean):
            facts["vector"] += 1
            regs.add(clean)
        else:
            regs.add(clean)
        pieces.append(clean)
    pieces.append(body[last:])
    body = "".join(pieces)

    body = re.sub(r"CALL_\((0x[0-9a-f]+ULL)\)\(\)", r"CALLN_(\1)", body)
    body = re.sub(r"CALL_\((0x[0-9a-f]+ULL)\)\(", r"CALLN_(\1, ", body)
    body = place_arguments(body, takes, machine, registers)
    # What a call gives is as wide as the heading of the function called
    # says: the register's other bytes are nothing the text speaks of.
    if results:
        body = re.sub(
            r"\bCALLN_\((0x[0-9a-f]+)ULL",
            lambda m: ("(%s)" % results[int(m.group(1), 16)]
                       if int(m.group(1), 16) in results else "") +
            m.group(0), body)
    # A call whose result the text gives two words on a machine of words
    # of four bytes returns a value of two registers.
    if machine.bits == 32:
        body = re.sub(r"\buint64_t (\w+) = CALLN_\(",
                      r"uint64_t \1 = CALLW_(", body)
    # A call that is not run passes nothing.
    body = re.sub("\x02\\d+\x02", "", body)
    # A jump to another function leaves with the registers as they are.
    body, jumps = re.subn(r"goto AT_\((0x[0-9a-f]+ULL)\);",
                          r"return CALLN_(\1);", body)
    if jumps:
        facts["jump_out"] += 1
    body = re.sub(r"\breturn ([^;]+);", r"return RETV(\1);", body)
    body = body.replace("RETV(\x03", "RETC(")
    body = re.sub(r"\breturn\s*;", "return 0;", body)
    # A string normally stands for its address. A compiler builtin may
    # instead require its literal payload, including the empty string.
    def restore_string(m):
        prefix, call, tag = m.groups()
        value = strings[int(tag)]
        sole = bool(call and closing.match(body, m.end()))
        if (call in ("__builtin_nan", "__builtin_nanf", "__builtin_nanl") and
            sole):
            return prefix + value
        return (prefix or "") + "((word_t)(uintptr_t)%s)" % value

    closing = re.compile(r"\s*\)")
    body = re.sub(r"((\b__builtin_\w+)\(\s*)?\x01(\d+)\x01",
                  restore_string, body)

    # A parameter the heading declares narrower than its register is a
    # variable of that width: the function reads the low bytes of what it
    # is passed, and what the text assigns it is cut to them. One it
    # declares a pointer is a variable of that type.
    narrow = {}
    for param in f.params.split(","):
        words = param.strip().rsplit(" ", 1)
        if len(words) == 2 and words[1] in argregs:
            wide = WIDE.match(words[0])
            if wide and int(wide.group(1)) < machine.bits:
                narrow[words[1]] = words[0]
            elif words[0].endswith("*"):
                # A pointer the heading declares: C computes on it as one.
                narrow[words[1]] = words[0][:-1] + " *"

    # Keep pointer arithmetic typed. Only simple copies to integer words
    # need conversion. A slot's address is a pointer regardless of the
    # slot's own type. Its destination may be another, word-sized slot.
    pointers = {name for name, kind in narrow.items() if kind.endswith("*")}
    pointers.update(name for name, kind in slots.items()
                    if kind.endswith(("*", "[]")))
    if re.search("&" + LOCAL, body):
        pointers.update("&" + name for name in slots
                        if below_entry(name, 0) is not None)
    if pointers:
        words = {reg for reg in regs if reg not in narrow and
                 reg not in floating and reg not in machine.flags and
                 not machine.is_vector(reg)}
        words.update(name for name, kind in slots.items()
                     if kind in (machine.word, "int%d_t" % machine.bits, "word_t"))
        body = word_copies(body, pointers, words)

    def incoming(reg):
        if reg in floating:
            return reg + "_bits_"
        return reg + "_passed_" if reg in narrow else reg

    # An integer argument register the heading gives a floating type is
    # passed as its bits.
    head = ["struct %s;" % tag for tag in f.records] + [
        "uint64_t def_%x(%s)" % (
        f.addr, ", ".join(["word_t " + incoming(r) for r in argregs] +
                          (["const word_t *stack_"] if machine.stack
                           else []) +
                          (["const uint64_t *float_"] if machine.floats
                           else []))), "{"]
    for name, kind in sorted(narrow.items()):
        if name not in floating:
            head.append("    %s %s = (%s)%s_passed_;" % (kind, name, kind, name))
    for name, kind in sorted(floating.items()):
        if name in argregs:
            value = "%s_of_(%s_bits_)" % (kind, name)
        elif name in float_params and name in machine.floats:
            value = "%s_argument_(float_[%d])" % (
                kind, machine.floats.index(name))
        elif name in float_params:
            facts["odd_parameter"] += 1
            value = "0"
        else:
            value = "0"
        head.append("    %s %s = %s;" % (kind, name, value))
    if "..." in f.params:
        facts["variadic"] += 1
    for param in f.params.split(","):
        name = param.strip().split(" ")[-1]
        if name and name != "..." and name not in argregs and \
                name not in passed and name not in machine.floats:
            facts["odd_parameter"] += 1
    for reg in sorted(regs - set(argregs) - set(floating)):
        kind = "word_t"
        if machine.wide and machine.is_vector(reg):
            kind = "uint128_t"
        elif reg in machine.flags:
            kind = "uint8_t"
        if reg in raw_params and reg in machine.floats:
            value = "float_[%d]" % machine.floats.index(reg)
        else:
            value = "(word_t)thread_block_()" if reg == machine.thread else "0"
        head.append("    %s %s = %s;" % (kind, reg, value))
    deepest = 0
    for name, kind in sorted(slots.items()):
        depth = below_entry(name, machine.bits // 8)
        if name == "return_address":
            where = "ESP_"
        elif depth is not None:
            deepest = max(deepest, depth)
            where = "ESP_ - 0x%x" % depth
        else:
            where = "ESP_ + 0x%x" % int(name.split("_")[1], 16)
        if kind == "uint8_t[]":
            head.append("#define %s ((uint8_t *)(%s))" % (name, where))
        else:
            head.append("#define %s (*(%s *)(%s))" %
                        (name, storage_type(kind, True), where))
    if slots or machine.stack:
        # The frame, with the stack pointer the function starts with as far
        # off the stack's alignment as a call of the machine leaves it; the
        # words passed on the stack lie right above it.
        head.insert(head.index("{") + 1,
                    "    uint8_t frame_[0x2000] __attribute__((aligned(64)));"
                    " uint8_t *ESP_ = frame_ + 0x%x; "
                    "__builtin_memset(frame_, 0, sizeof frame_);"
                    % (0x1c00 - machine.pushed) +
                    (" __builtin_memcpy(ESP_ + %d, stack_, %d);" % (
                        machine.pushed, machine.stack * machine.bits // 8)
                     if machine.stack else ""))
        if deepest > 0x1b00:
            facts["deep_frame"] += 1
    tail = ["    return 0;", "}"] + ["#undef " + n for n in sorted(slots)]
    return "\n".join(head) + "\n" + body + "\n" + "\n".join(tail) + "\n"


# The most bytes a value of the text has: a vector register of 64 bytes and
# the state an instruction gives back beside it.
WIDEST_VALUE = 72

PRELUDE = r"""
#include <stdint.h>
/* A register, and an address, of the image's machine. */
typedef @WORD@ word_t;
typedef unsigned __int128 uint128_t;
typedef __int128 int128_t;
typedef uint128_t mem_uint128_t __attribute__((aligned(1), may_alias));
typedef int128_t mem_int128_t __attribute__((aligned(1), may_alias));
/* Widths C has no type for: enough to compile; such functions are not run. */
@ODD_WIDTHS@
/* The operand is 32 bits even if its register is wider. */
static inline uint32_t lzcount32_(uint32_t x) {
  return x ? (uint32_t)__builtin_clz(x) : 32;
}

/* A target instruction does not call libm to set errno. */
#if defined(__clang__)
#if (!__STDC_HOSTED__ && __has_builtin(__builtin_elementwise_sqrt))
#define sqrt_(x) __builtin_elementwise_sqrt((double)(x))
#define sqrtf_(x) __builtin_elementwise_sqrt((float)(x))
#endif
#endif
#ifndef sqrt_
#define sqrt_(x) __builtin_sqrt(x)
#define sqrtf_(x) __builtin_sqrtf(x)
#endif

/* Do not fuse separately rounded instructions. Explicit fma stays fused. */
#if (!__STDC_HOSTED__ && defined(__clang__))
#pragma clang fp contract(off)
#endif

extern uint64_t BASE_;
extern int has_result_;
extern int wide_result_;
uint64_t call_machine_(uint64_t target, uint64_t *args);
uint64_t call_machine_pair_(uint64_t target, uint64_t *args);
uint64_t second_result_();
uint64_t float_result_();
uint64_t import_(void);
uint64_t guard_broken_(void);
uint64_t thread_block_(void);
/* An address of the image, as wide as the machine's addresses. */
#define AT_(x) ((word_t)(BASE_ + (x)))
/* What the text returns: a register's width of it, or all of a wider
   value, as a floating result is on a machine of narrower registers. */
#define RESULT_(x)                                                             \
  _Generic((x), double: double_bits_((double)(x)),                             \
           long double: double_bits_((double)(x)),                             \
           float: float_bits_((float)(x)),                                     \
           default: (sizeof(x) > sizeof(word_t) ? (uint64_t)(x)                \
                                                : (uint64_t)(word_t)(x)))
/* An integer of two words a machine of words of four bytes returns in two
   registers. */
#define WIDE_(x)                                                               \
  _Generic((x), double: 0, long double: 0, float: 0,                           \
           default: sizeof(word_t) == 4 && sizeof(x) == 8)
#define RETV(x) (has_result_ = 1, wide_result_ = WIDE_(x), RESULT_(x))
/* The result of the function another was left through. */
#define RETC(x) (has_result_ = 2, wide_result_ = 0, RESULT_(x))
#define CALLN_(addr, ...) \
  call_machine_(BASE_ + (addr), (uint64_t[16]){__VA_ARGS__})
/* A call of what returns a value of two registers. */
#define CALLW_(addr, ...) \
  call_machine_pair_(BASE_ + (addr), (uint64_t[16]){__VA_ARGS__})
#define CALLP_(x, ...) \
  call_machine_((uint64_t)(x), (uint64_t[16]){__VA_ARGS__})
#define IMPORT_(...) import_()
#define GUARD_BROKEN_(...) guard_broken_()
#define __left_by_call(x) 0
/* The check an instruction makes of an address or of a jump's destination:
   it faults where the value is not a multiple of the alignment. A masked
   store makes none where its mask, the third operand, is zero. */
#define __neverd_require_aligned(...) REQUIRE_ALIGNED_(__VA_ARGS__, 1, 0)
#define REQUIRE_ALIGNED_(x, a, stores, ...)                                    \
  ((void)((stores) && (uint64_t)(x) % (uint64_t)(a)                            \
              ? *(volatile char *)(uintptr_t)1                                 \
              : 0))
#define __second_result second_result_
#define __float_result float_result_
/* A sum's carry, a sum's signed overflow and a difference's signed
   overflow, at the width of the first operand. */
static inline uint64_t width_mask_(unsigned size) {
  return size >= 8 ? ~0ULL : (1ULL << (8 * size)) - 1;
}
static inline int64_t signed_of_(uint64_t x, unsigned size) {
  return size >= 8 ? (int64_t)x
                   : (int64_t)(x << (64 - 8 * size)) >> (64 - 8 * size);
}
static inline uint8_t carry_of_(uint64_t a, uint64_t b, unsigned size) {
  const uint64_t m = width_mask_(size);
  a &= m;
  b &= m;
  return ((a + b) & m) < a;
}
static inline uint8_t overflow_of_(uint64_t a, uint64_t b, unsigned size,
                                   int sub) {
  const int64_t x = signed_of_(a, size), y = signed_of_(b, size);
  int64_t r;
  if (size >= 8)
    return sub ? __builtin_sub_overflow(x, y, &r)
               : __builtin_add_overflow(x, y, &r);
  r = sub ? x - y : x + y;
  return r != signed_of_((uint64_t)r, size);
}
#define __int_carry8(a, b) carry_of_((uint64_t)(a), (uint64_t)(b), sizeof(a))
#define __int_sovf8(a, b)                                                      \
  overflow_of_((uint64_t)(a), (uint64_t)(b), sizeof(a), 0)
#define __int_sbor8(a, b)                                                      \
  overflow_of_((uint64_t)(a), (uint64_t)(b), sizeof(a), 1)
/* The bits of a floating value and back; a value of four bytes as the
   machine's register holds it, boxed where the machine boxes it. */
#define FLOAT_BOX_ @FLOAT_BOX@ULL
static inline uint64_t double_bits_(double x) {
  uint64_t r;
  __builtin_memcpy(&r, &x, 8);
  return r;
}
static inline uint64_t float_bits_(float x) {
  uint32_t r;
  __builtin_memcpy(&r, &x, 4);
  return r | FLOAT_BOX_;
}
static inline double double_of_(uint64_t b) {
  double r;
  __builtin_memcpy(&r, &b, 8);
  return r;
}
static inline float float_of_(uint64_t b) {
  const uint32_t n = (uint32_t)b;
  float r;
  __builtin_memcpy(&r, &n, 4);
  return r;
}
/* An argument as the function reads it from its register: a float that is
   not boxed where the machine boxes is a NaN. */
#define double_argument_(b) double_of_(b)
#define float_argument_(b)                                                     \
  (FLOAT_BOX_ && ((b) & FLOAT_BOX_) != FLOAT_BOX_ ? __builtin_nanf("")         \
                                                  : float_of_(b))
/* A floating value converted to an integer toward zero. C leaves a value
   the type cannot hold, and a NaN, undefined; the machine does not.
   Saturating, as every architecture but x86 converts: the nearest integer
   the type holds, and zero for a NaN. Indefinite, as x86 converts: the
   least signed or the greatest unsigned integer for every value whose
   integer part the type cannot hold. Compare with an exact power of two just
   beyond the range. Return the integer limits directly: converting INT64_MAX
   to double rounds up, and long double can require a quad-precision runtime
   even when the input is only a double. */
#define SATURATE_(T, lo, hi, past, x)                                          \
  (__extension__({                                                             \
    __typeof__(x) v_ = (x);                                                    \
    (v_ != v_ ? (T)0                                                           \
              : (v_ <= (lo) ? (T)(lo) : (v_ >= (past) ? (T)(hi) : (T)v_)));    \
  }))
#define INDEFINITE_(T, below, above, bad, x)                                   \
  (__extension__({                                                             \
    __typeof__(x) v_ = (x);                                                    \
    v_ > (below) && v_ < (above) ? (T)v_ : (T)(bad);                           \
  }))
#define __saturate_int8(x) SATURATE_(int8_t, INT8_MIN, INT8_MAX, 0x1p7, x)
#define __saturate_int16(x) SATURATE_(int16_t, INT16_MIN, INT16_MAX, 0x1p15, x)
#define __saturate_int32(x) SATURATE_(int32_t, INT32_MIN, INT32_MAX, 0x1p31, x)
#define __saturate_int64(x) SATURATE_(int64_t, INT64_MIN, INT64_MAX, 0x1p63, x)
#define __saturate_uint8(x) SATURATE_(uint8_t, 0, UINT8_MAX, 0x1p8, x)
#define __saturate_uint16(x) SATURATE_(uint16_t, 0, UINT16_MAX, 0x1p16, x)
#define __saturate_uint32(x) SATURATE_(uint32_t, 0, UINT32_MAX, 0x1p32, x)
#define __saturate_uint64(x) SATURATE_(uint64_t, 0, UINT64_MAX, 0x1p64, x)
#define __indefinite_int8(x) INDEFINITE_(int8_t, -129.0L, 128.0L, INT8_MIN, x)
#define __indefinite_int16(x)                                                  \
  INDEFINITE_(int16_t, -32769.0L, 32768.0L, INT16_MIN, x)
#define __indefinite_int32(x)                                                  \
  INDEFINITE_(int32_t, -2147483649.0L, 2147483648.0L, INT32_MIN, x)
#define __indefinite_int64(x)                                                  \
  INDEFINITE_(int64_t, -9223372036854775809.0L, 9223372036854775808.0L,      \
              INT64_MIN, x)
#define __indefinite_uint8(x) INDEFINITE_(uint8_t, -1.0L, 256.0L, UINT8_MAX, x)
#define __indefinite_uint16(x)                                                 \
  INDEFINITE_(uint16_t, -1.0L, 65536.0L, UINT16_MAX, x)
#define __indefinite_uint32(x)                                                 \
  INDEFINITE_(uint32_t, -1.0L, 4294967296.0L, UINT32_MAX, x)
#define __indefinite_uint64(x)                                                 \
  INDEFINITE_(uint64_t, -1.0L, 18446744073709551616.0L, UINT64_MAX, x)
#ifndef __clang__
#define __builtin_bit_cast(T, x)                                               \
  (__extension__({                                                             \
    __typeof__(x) from_ = (x);                                                 \
    T to_;                                                                     \
    __builtin_memcpy(&to_, &from_, sizeof to_);                                \
    to_;                                                                       \
  }))
#endif
/* The smaller or larger of two numbers, a NaN of either, -0 below +0. */
#define FLOAT_EXTREME_(name, type, less)                                       \
  static inline type name(type a, type b) {                                    \
    if (a != a || b != b)                                                      \
      return a + b;                                                            \
    if (a == b)                                                                \
      return !!__builtin_signbit(a) == less ? a : b;                           \
    return (a < b) == less ? a : b;                                            \
  }
FLOAT_EXTREME_(__float_min32, float, 1)
FLOAT_EXTREME_(__float_min64, double, 1)
FLOAT_EXTREME_(__float_max32, float, 0)
FLOAT_EXTREME_(__float_max64, double, 0)
/* The operations SSE makes in each lane of a register, under Intel's names
   (PACKED), on the register's 16 bytes. */
typedef union {
  uint128_t all;
  float ps[4];
  double pd[2];
  uint32_t mask_ps[4];
  uint64_t mask_pd[2];
  int32_t epi32[4];
} lanes_;
#define PACKED_(name, to, count, value)                                        \
  static inline uint128_t name(uint128_t x, uint128_t y, uint128_t z) {        \
    const lanes_ a = {x}, b = {y}, c = {z};                                    \
    lanes_ r = {0};                                                            \
    (void)a, (void)b, (void)c;                                                 \
    for (int k = 0; k < (count); ++k)                                          \
      r.to[k] = (value);                                                       \
    return r.all;                                                              \
  }
#define PACKED_FLOATS_(op, value, value_f)                                     \
  PACKED_(op##_pd_, pd, 2, value(pd))                                          \
  PACKED_(op##_ps_, ps, 4, value_f(ps))
#define ADD_(t) a.t[k] + b.t[k]
#define SUB_(t) a.t[k] - b.t[k]
#define MUL_(t) a.t[k] * b.t[k]
#define DIV_(t) a.t[k] / b.t[k]
#define MIN_(t) a.t[k] < b.t[k] ? a.t[k] : b.t[k]
#define MAX_(t) a.t[k] > b.t[k] ? a.t[k] : b.t[k]
#define SQRT_(t) sqrt_(a.t[k])
#define SQRTF_(t) sqrtf_(a.t[k])
#define ROUND_(t) __builtin_roundeven(a.t[k])
#define ROUNDF_(t) __builtin_roundevenf(a.t[k])
#define FLOOR_(t) __builtin_floor(a.t[k])
#define FLOORF_(t) __builtin_floorf(a.t[k])
#define CEIL_(t) __builtin_ceil(a.t[k])
#define CEILF_(t) __builtin_ceilf(a.t[k])
#define FMADD_(t) __builtin_fma(a.t[k], b.t[k], c.t[k])
#define FMADDF_(t) __builtin_fmaf(a.t[k], b.t[k], c.t[k])
#define FMSUB_(t) __builtin_fma(a.t[k], b.t[k], -c.t[k])
#define FMSUBF_(t) __builtin_fmaf(a.t[k], b.t[k], -c.t[k])
#define FNMADD_(t) __builtin_fma(-a.t[k], b.t[k], c.t[k])
#define FNMADDF_(t) __builtin_fmaf(-a.t[k], b.t[k], c.t[k])
#define FNMSUB_(t) __builtin_fma(-a.t[k], b.t[k], -c.t[k])
#define FNMSUBF_(t) __builtin_fmaf(-a.t[k], b.t[k], -c.t[k])
PACKED_FLOATS_(add, ADD_, ADD_)
PACKED_FLOATS_(sub, SUB_, SUB_)
PACKED_FLOATS_(mul, MUL_, MUL_)
PACKED_FLOATS_(div, DIV_, DIV_)
PACKED_FLOATS_(min, MIN_, MIN_)
PACKED_FLOATS_(max, MAX_, MAX_)
PACKED_FLOATS_(sqrt, SQRT_, SQRTF_)
PACKED_FLOATS_(round, ROUND_, ROUNDF_)
PACKED_FLOATS_(floor, FLOOR_, FLOORF_)
PACKED_FLOATS_(ceil, CEIL_, CEILF_)
PACKED_FLOATS_(fmadd, FMADD_, FMADDF_)
PACKED_FLOATS_(fmsub, FMSUB_, FMSUBF_)
PACKED_FLOATS_(fnmadd, FNMADD_, FNMADDF_)
PACKED_FLOATS_(fnmsub, FNMSUB_, FNMSUBF_)
PACKED_(cvtepi32_ps_, ps, 4, (float)a.epi32[k])
PACKED_(cvtepi32_pd_, pd, 2, a.epi32[k])
PACKED_(cvtps_pd_, pd, 2, a.ps[k])
PACKED_(cvtpd_ps_, ps, 2, (float)a.pd[k])
PACKED_(cvttps_epi32_, epi32, 4, __indefinite_int32(a.ps[k]))
PACKED_(cvttpd_epi32_, epi32, 2, __indefinite_int32(a.pd[k]))
/* The outcomes each predicate of a comparison holds for: 1 for less, 2 for
   equal, 4 for greater and 8 for two numbers that do not compare. */
static const uint8_t predicates_[16] = {2,  1, 3,  8, 13, 14, 12, 7,
                                        10, 9, 11, 0, 5,  6,  4,  15};
#define COMPARED_(t)                                                           \
  (predicates_[(unsigned)z % 16] &                                             \
           (a.t[k] < b.t[k]    ? 1                                             \
            : a.t[k] == b.t[k] ? 2                                             \
            : a.t[k] > b.t[k]  ? 4                                             \
                               : 8)                                            \
       ? -1                                                                    \
       : 0)
PACKED_(cmp_ps_, mask_ps, 4, COMPARED_(ps))
PACKED_(cmp_pd_, mask_pd, 2, COMPARED_(pd))
#define __fs_base thread_block_()
#define __gs_base thread_block_()
"""

HARNESS = r"""
#include <elf.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <setjmp.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/personality.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef EMULATED
#include <unicorn/unicorn.h>
#endif

uint64_t BASE_;
int has_result_;
int wide_result_;
/* The value of two registers the first and second result registers hold:
   the first holds the low half on the little-endian machines run. */
#define PAIR_(first, second)                                                   \
  ((uint64_t)(uint32_t)(second) << 32 | (uint32_t)(first))
#define ARENA_SIZE 0x4000
#define RESULT_FD 3
/* The registers that carry arguments, the words passed on the stack after
   them where the convention passes any there, and both together: the
   arguments of a call are an array of that many, registers first. */
#define REGISTERS @REGISTERS@
#define STACK_WORDS @STACK_WORDS@
#define ARGUMENTS (REGISTERS + STACK_WORDS)
/* The floating registers that carry arguments, and what a call passes in
   them: only the call of the function a trial runs passes any. */
#define FLOAT_REGISTERS @FLOATS@
static uint64_t float_args_[8];
static int passes_floats_;
static uint8_t *arena_, *pristine_;
static sigjmp_buf env_;
/* Why a run ended early: a fault, the end of its time, the routine that
   reports a broken stack guard, or a return to somewhere other than the
   caller, after something overwrote the address the code kept. */
enum {
  FAULTED = 1,
  OUT_OF_TIME = 2,
  GUARD_BROKEN = 3,
  RETURNED_ELSEWHERE = 4,
  TRAPPED = 5
};
static volatile int why_;
static volatile int emulating_;
static void on_signal(int sig) {
  /* A fault of the emulator is not a fault of the code it runs. */
  if (emulating_) _exit(5);
  why_ = sig == SIGALRM ? OUT_OF_TIME : FAULTED;
  siglongjmp(env_, 1);
}
/* The routine a function calls when the stack guard it kept is broken. */
uint64_t guard_broken_(void) {
  why_ = GUARD_BROKEN;
  siglongjmp(env_, 1);
}

#ifndef EMULATED
static uint64_t guard_ = 0x5bd1e995a3c59ac3ULL;
#define GUARD_AT ((uint64_t)&guard_)
#define FAIL_AT ((uint64_t)guard_broken_)
uint64_t thread_block_(void) { return (uint64_t)__builtin_thread_pointer(); }
static void reset_thread_block_(void) {}

/* Calls fn(args[0..5]) with xmm0 to xmm7 from floats[0..7] and every other
   register the text may name set to zero, as the text's own variables
   start; out gets rax, rdx and xmm0. */
void native_call(void *fn, uint64_t *args, uint64_t *out,
                 const uint64_t *floats);
__asm__(".text\n.globl native_call\nnative_call:\n"
        " push %rbx\n push %rbp\n push %r12\n push %r13\n push %r14\n"
        " push %r15\n push %rdx\n"
        " movq 0(%rcx),%xmm0\n movq 8(%rcx),%xmm1\n movq 16(%rcx),%xmm2\n"
        " movq 24(%rcx),%xmm3\n movq 32(%rcx),%xmm4\n movq 40(%rcx),%xmm5\n"
        " movq 48(%rcx),%xmm6\n movq 56(%rcx),%xmm7\n"
        " mov %rdi,%r11\n mov %rsi,%r10\n"
        " mov 0(%r10),%rdi\n mov 8(%r10),%rsi\n mov 16(%r10),%rdx\n"
        " mov 24(%r10),%rcx\n mov 32(%r10),%r8\n mov 40(%r10),%r9\n"
        " xor %eax,%eax\n xor %r10d,%r10d\n xor %ebx,%ebx\n xor %ebp,%ebp\n"
        " xor %r12d,%r12d\n xor %r13d,%r13d\n xor %r14d,%r14d\n"
        " xor %r15d,%r15d\n"
        " call *%r11\n"
        " mov (%rsp),%rcx\n mov %rax,0(%rcx)\n mov %rdx,8(%rcx)\n"
        " movq %xmm0,16(%rcx)\n"
        " pop %rdx\n pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %rbp\n"
        " pop %rbx\n ret\n");
static void machine_call(uint64_t target, uint64_t *args, uint64_t *out) {
  static const uint64_t none[8];
  native_call((void *)target, args, out, passes_floats_ ? float_args_ : none);
}

/* Each trial of either side runs on a stack of its own that is clear when
   the trial starts, as the emulator's stacks are: a value the code reads
   before it writes it, as a field of a structure it leaves unset, is then
   zero on both sides and in every run, wherever the system put the
   process's own stack and whatever it left there. Below it lies a page
   nothing may touch. */
#define TRIAL_STACK_SIZE 0x400000ULL
static uint8_t *trial_stack_;
static void map_trial_stack_(void) {
  uint8_t *at = mmap(0, TRIAL_STACK_SIZE + 0x1000, PROT_NONE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (at == MAP_FAILED ||
      mprotect(at + 0x1000, TRIAL_STACK_SIZE, PROT_READ | PROT_WRITE)) {
    perror("trial stack");
    exit(2);
  }
  trial_stack_ = at + 0x1000;
}
#else
/* What the image's code and the text both use lies at the same addresses
   for both, and low enough for a register of any machine: the image, the
   arena, the thread's block with the stack guard in it, a page the code
   returns to, the stack the code runs on and the stack the text runs on. */
#define IMAGE_AT 0x10000000ULL
#define ARENA_AT 0x60000000ULL
#define THREAD_AT 0x61000000ULL
#define THREAD_SIZE 0x2000ULL
#define RETURN_AT 0x62000000ULL
#define CODE_STACK_AT 0x68000000ULL
#define CODE_STACK_SIZE 0x40000ULL
#define TEXT_STACK_AT 0x70000000ULL
#define TEXT_STACK_SIZE 0x400000ULL
#define GUARD_AT (THREAD_AT + 0x1800)
/* Nothing is mapped here: code that comes here reports a broken guard. */
#define FAIL_AT 0x63000000ULL
/* The blocks of code one emulated call may run before it is out of time. */
#define BLOCK_LIMIT 200000UL
/* Bytes below the stack pointer a function that calls nothing may use,
   and some more. */
#define RED_ZONE 160
static uc_engine *uc_;
static uc_context *fresh_;
static unsigned long blocks_;
/* The lowest address of the code's stack that may hold something, and the
   stack pointer where the block before this one started. */
static uint64_t used_from_, stack_before_;
@MACHINE@
/* The thread pointer is in the middle of the block: a machine keeps what
   belongs to the thread on one side of it or the other, unless it says
   how far off. */
#ifndef MACHINE_THREAD_POINTER
#define MACHINE_THREAD_POINTER (THREAD_AT + THREAD_SIZE / 2)
#endif
uint64_t thread_block_(void) { return MACHINE_THREAD_POINTER; }
static void reset_thread_block_(void) {
  uint64_t *words = (uint64_t *)THREAD_AT;
  for (unsigned i = 0; i < THREAD_SIZE / 8; i++)
    words[i] = 0x5bd1e995a3c59ac3ULL * (i + 1);
}
/* Clears the code's stack below the stack pointer once the stack pointer
   has gone up: a call returned or a frame was left, and what is below is
   nothing the code may rely on. The text's calls each start on a clear
   stack, so a value read before it is written, such as the padding of a
   structure, is then the same on both sides. */
static void clear_below_(uc_engine *uc) {
  uint64_t sp = 0;
  uc_reg_read(uc, STACK_REGISTER, &sp);
  if (sp < CODE_STACK_AT + RED_ZONE || sp > CODE_STACK_AT + CODE_STACK_SIZE)
    return;
  if (sp - RED_ZONE < used_from_) used_from_ = sp - RED_ZONE;
  if (sp > stack_before_) {
    memset((void *)used_from_, 0, sp - used_from_);
    used_from_ = sp;
  }
  stack_before_ = sp;
}
static void on_block(uc_engine *uc, uint64_t address, uint32_t size,
                     void *user) {
  (void)address;
  (void)size;
  (void)user;
  if (++blocks_ > BLOCK_LIMIT) {
    uc_emu_stop(uc);
    return;
  }
  clear_below_(uc);
}

/* Runs the machine code at target as a call with these arguments, every
   other register zero, as the text's own variables start; out gets the
   result, its second register and the floating one. Returns why it ended
   early, or zero. */
static int emulate_(uint64_t target, uint64_t *args, uint64_t *out) {
  uint64_t sp = CODE_STACK_AT + CODE_STACK_SIZE - 0x400, value = RETURN_AT;
  const uint64_t entered_at = sp;
  uint8_t wide[64];
  sigset_t timer, before;
  /* The timer does not interrupt the emulator: it is delivered after. */
  sigemptyset(&timer);
  sigaddset(&timer, SIGALRM);
  sigprocmask(SIG_BLOCK, &timer, &before);
  uc_context_restore(uc_, fresh_);
  for (int i = 0; i < REGISTERS; i++)
    uc_reg_write(uc_, arguments_[i], &args[i]);
#if FLOAT_REGISTERS
  {
    static const int float_arguments_[] = {@FLOAT_ARGUMENTS@};
    /* As wide as a vector register: a narrower one takes the low word. */
    for (int i = 0; i < FLOAT_REGISTERS && passes_floats_; i++) {
      const uint64_t lanes[2] = {float_args_[i], 0};
      uc_reg_write(uc_, float_arguments_[i], lanes);
    }
  }
#endif
  used_from_ = stack_before_ = sp;
#ifdef LINK_REGISTER
  uc_reg_write(uc_, LINK_REGISTER, &value);
#else
  /* The words passed on the stack lie above the address the code returns
     to, which a call leaves at the stack pointer. */
  for (int i = 0; i < STACK_WORDS; i++) {
    const word_t passed = (word_t)args[REGISTERS + i];
    memcpy((void *)(sp + i * sizeof passed), &passed, sizeof passed);
  }
  sp -= sizeof(word_t);
  memcpy((void *)sp, &value, sizeof(word_t));
#endif
  uc_reg_write(uc_, STACK_REGISTER, &sp);
  blocks_ = 0;
  emulating_ = 1;
#ifndef MACHINE_ENTRY
#define MACHINE_ENTRY(target) (target)
#endif
#ifdef MACHINE_ENTER
  MACHINE_ENTER(target);
#endif
  uc_err err = uc_emu_start(uc_, MACHINE_ENTRY(target), RETURN_AT, 0, 0);
  emulating_ = 0;
  /* The stack is clear again for the next call, wherever this one ended. */
  clear_below_(uc_);
  used_from_ = used_from_ > CODE_STACK_AT + 0x1000 ? used_from_ - 0x1000
                                                   : CODE_STACK_AT;
  memset((void *)used_from_, 0, CODE_STACK_AT + CODE_STACK_SIZE - used_from_);
  uc_reg_read(uc_, COUNTER_REGISTER, &value);
  uc_reg_read(uc_, STACK_REGISTER, &sp);
  /* Code that has given its frame back and has let go of the address it
     was called from, by taking it off the stack or by loading another into
     the link register, returned through an address that was overwritten.
     A jump through a pointer still holds the address. */
  int returned = sp >= entered_at;
#ifdef LINK_REGISTER
  uint64_t link = RETURN_AT;
  uc_reg_read(uc_, LINK_REGISTER, &link);
  returned = returned && link != RETURN_AT;
#endif
  int why = blocks_ > BLOCK_LIMIT ? OUT_OF_TIME
            : value == RETURN_AT && err == UC_ERR_OK ? 0
            : value == FAIL_AT ? GUARD_BROKEN
            : (err == UC_ERR_FETCH_UNMAPPED || err == UC_ERR_FETCH_PROT) &&
                      returned
                  ? RETURNED_ELSEWHERE
                  : FAULTED;
#ifdef MACHINE_LEAVES_OUT_TRAPS
  /* An exception that is no fault of memory, or an access that is not
     aligned, which the emulator tells apart: a trap of the machine. */
  if (why == FAULTED &&
      (err == UC_ERR_EXCEPTION || err == UC_ERR_READ_UNALIGNED ||
       err == UC_ERR_WRITE_UNALIGNED || err == UC_ERR_FETCH_UNALIGNED))
    why = TRAPPED;
#endif
  if (!why) {
    uc_reg_read(uc_, RESULT_REGISTER, &out[0]);
    uc_reg_read(uc_, SECOND_REGISTER, &out[1]);
    memset(wide, 0, sizeof wide);
    uc_reg_read(uc_, FLOAT_REGISTER, wide);
    memcpy(&out[2], wide, 8);
#ifdef MACHINE_X87_RESULT
    {
      uint16_t status = 0;
      uc_reg_read(uc_, UC_X86_REG_FPSW, &status);
      if (((status >> 11) & 7) != 0) {
        long double top = 0;
        memset(wide, 0, sizeof wide);
        uc_reg_read(uc_, UC_X86_REG_FP0 + ((status >> 11) & 7), wide);
        memcpy(&top, wide, 10);
        const double rounded = (double)top;
        memcpy(&out[2], &rounded, 8);
      }
    }
#endif
  }
  sigprocmask(SIG_SETMASK, &before, 0);
  return why;
}
/* The same for the text: a call that ends early ends the text's run, as a
   fault. Where the code the text calls returns is the code's own affair. */
static void machine_call(uint64_t target, uint64_t *args, uint64_t *out) {
  const int why = emulate_(target, args, out);
  if (why) {
    why_ = why == RETURNED_ELSEWHERE ? FAULTED : why;
    siglongjmp(env_, 1);
  }
}

static void *place_(uint64_t at, uint64_t size) {
  void *got = mmap((void *)at, size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  if (got != (void *)at) {
    fprintf(stderr, "cannot map 0x%lx bytes at 0x%lx\n", (unsigned long)size,
            (unsigned long)at);
    exit(2);
  }
  return got;
}
static void share_(uint64_t at, uint64_t size, uint32_t access) {
  if (uc_mem_map_ptr(uc_, at, size, access, (void *)at) != UC_ERR_OK) {
    fprintf(stderr, "the emulator does not map 0x%lx bytes at 0x%lx\n",
            (unsigned long)size, (unsigned long)at);
    exit(2);
  }
}
/* Where the image's first byte lies past BASE_: its link address where it
   is mapped as linked, and zero otherwise. */
static uint64_t IMAGE_LOW_;
static void open_emulator(uint64_t image_size) {
  const uint32_t data = UC_PROT_READ | UC_PROT_WRITE;
  uc_hook hook;
  uint64_t thread;
  if (uc_open(MACHINE_ARCH, MACHINE_MODE, &uc_) != UC_ERR_OK) {
    fprintf(stderr, "the emulator does not open for the machine\n");
    exit(2);
  }
#ifdef MACHINE_MODEL
  uc_ctl_set_cpu_model(uc_, MACHINE_MODEL);
#endif
  place_(THREAD_AT, THREAD_SIZE);
  place_(RETURN_AT, 0x1000);
  place_(CODE_STACK_AT, CODE_STACK_SIZE);
  place_(TEXT_STACK_AT, TEXT_STACK_SIZE);
  share_(BASE_ + IMAGE_LOW_, image_size - IMAGE_LOW_, UC_PROT_ALL);
  share_(ARENA_AT, ARENA_SIZE, data);
  share_(THREAD_AT, THREAD_SIZE, data);
  share_(RETURN_AT, 0x1000, UC_PROT_READ | UC_PROT_EXEC);
  share_(CODE_STACK_AT, CODE_STACK_SIZE, data);
  share_(TEXT_STACK_AT, TEXT_STACK_SIZE, data);
  if (uc_hook_add(uc_, &hook, UC_HOOK_BLOCK, on_block, 0, 1, 0) != UC_ERR_OK ||
      uc_context_alloc(uc_, &fresh_) != UC_ERR_OK) {
    fprintf(stderr, "the emulator does not set up\n");
    exit(2);
  }
  machine_setup_();
  thread = thread_block_();
#ifdef THREAD_REGISTER
  uc_reg_write(uc_, THREAD_REGISTER, &thread);
#else
  (void)thread;
#endif
  uc_context_save(uc_, fresh_);
}
#endif

/* Calls fn(arg) on the stack that ends at top. */
void on_stack_(void (*fn)(void *), void *arg, void *top);
__asm__(".text\n.globl on_stack_\non_stack_:\n"
        " push %rbp\n mov %rsp,%rbp\n mov %rdx,%rsp\n mov %rdi,%rax\n"
        " mov %rsi,%rdi\n call *%rax\n mov %rbp,%rsp\n pop %rbp\n ret\n");

static uint64_t last_out_[3];
uint64_t call_machine_(uint64_t target, uint64_t *args) {
  machine_call(target, args, last_out_);
  return last_out_[0];
}
uint64_t call_machine_pair_(uint64_t target, uint64_t *args) {
  machine_call(target, args, last_out_);
  return PAIR_(last_out_[0], last_out_[1]);
}
uint64_t second_result_(void) { return last_out_[1]; }
uint64_t float_result_(void) { return last_out_[2]; }
/* An import is not resolved in the mapped image: a call of one faults there,
   and here. */
uint64_t import_(void) {
  *(volatile char *)8 = 0;
  return 0;
}

typedef uint64_t text_function(@TEXT_PARAMETERS@);
struct entry {
  uint64_t addr;
  text_function *text;
  /* The text leaves the function's stack protector out. */
  int unguarded;
  /* The bits of the result register the heading says hold the result. */
  uint64_t result;
};
static const struct entry table_[];
static const unsigned count_;

static uint64_t rng_;
static uint64_t next_(void) {
  rng_ ^= rng_ << 13;
  rng_ ^= rng_ >> 7;
  rng_ ^= rng_ << 17;
  return rng_;
}

#ifdef MACHINE_R_TYPE
#define R_TYPE(info) MACHINE_R_TYPE(info)
#define R_SYM(info) MACHINE_R_SYM(info)
#endif
#if @BITS@ == 64
typedef Elf64_Ehdr Ehdr;
typedef Elf64_Phdr Phdr;
typedef Elf64_Dyn Dyn;
typedef Elf64_Sym Sym;
typedef Elf64_Rela Rela;
typedef Elf64_Rel Rel;
#ifndef R_TYPE
#define R_TYPE(info) ELF64_R_TYPE(info)
#define R_SYM(info) ELF64_R_SYM(info)
#endif
#else
typedef Elf32_Ehdr Ehdr;
typedef Elf32_Phdr Phdr;
typedef Elf32_Dyn Dyn;
typedef Elf32_Sym Sym;
typedef Elf32_Rela Rela;
typedef Elf32_Rel Rel;
#define R_TYPE(info) ELF32_R_TYPE(info)
#define R_SYM(info) ELF32_R_SYM(info)
#endif

/* Applies one relocation of the kinds the run resolves: a relative one, and
   one against a symbol the image itself defines, as the loader does when
   nothing else defines the symbol first. An addend the record does not
   carry is what the slot holds. */
static void relocate_(uint8_t *base, uint64_t offset, uint64_t info,
                      int has_addend, int64_t addend, uint64_t symtab,
                      uint64_t strtab) {
  const unsigned type = R_TYPE(info);
  word_t *slot = (word_t *)(base + offset);
  if (!has_addend) addend = (int64_t)*slot;
  /* A relative relocation that names a symbol adds the symbol's address
     in place of the image's. */
  const int named = type == @RELATIVE@ && R_SYM(info) != 0;
  if (type == @RELATIVE@ && !named)
    *slot = (word_t)((uint64_t)base + addend);
  if ((type == @CALL_SLOT@ || type == @DATA_SLOT@ || type == @ABSOLUTE@ ||
       named) &&
      symtab) {
    Sym *sym = (Sym *)(base + symtab) + R_SYM(info);
    unsigned kind = ELF64_ST_TYPE(sym->st_info);
    if (sym->st_shndx != SHN_UNDEF && kind != STT_GNU_IFUNC && kind != STT_TLS)
      *slot = (word_t)((uint64_t)base + sym->st_value +
                       (type == @ABSOLUTE@ || named ? addend : 0));
    else if (sym->st_shndx == SHN_UNDEF && type != @CALL_SLOT@ && strtab &&
             !strcmp((char *)base + strtab + sym->st_name,
                     "__stack_chk_guard"))
      *slot = (word_t)GUARD_AT;
    else if (sym->st_shndx == SHN_UNDEF && strtab &&
             !strcmp((char *)base + strtab + sym->st_name, "__stack_chk_fail"))
      *slot = (word_t)FAIL_AT;
  }
}

/* Maps the image's segments and applies its relocations. Imports stay
   unresolved, but for the variable that holds the stack guard and the
   routine that reports a broken one. Returns the bytes mapped. */
static uint64_t map_image(const char *path) {
  int fd = open(path, O_RDONLY);
  if (fd < 0) {
    perror("open");
    exit(2);
  }
  off_t size = lseek(fd, 0, SEEK_END);
  uint8_t *file = mmap(0, size, PROT_READ, MAP_PRIVATE, fd, 0);
  if (file == MAP_FAILED || size < (off_t)sizeof(Ehdr)) {
    fprintf(stderr, "cannot read the image\n");
    exit(2);
  }
  Ehdr *eh = (Ehdr *)file;
  Phdr *ph = (Phdr *)(file + eh->e_phoff);
  uint64_t top = 0, low = ~0ULL;
  for (int i = 0; i < eh->e_phnum; i++) {
    if (ph[i].p_type != PT_LOAD) continue;
    if (ph[i].p_vaddr + ph[i].p_memsz > top)
      top = ph[i].p_vaddr + ph[i].p_memsz;
    if ((ph[i].p_vaddr & ~0xfffULL) < low) low = ph[i].p_vaddr & ~0xfffULL;
  }
  top = (top + 0xfff) & ~0xfffULL;
#ifdef EMULATED
  /* An executable linked for fixed addresses has them in its code: it is
     mapped where it was linked. Anything else goes to the image's place. */
  uint8_t *base = 0;
  if (eh->e_type == ET_EXEC) {
    place_(low, top - low);
    IMAGE_LOW_ = low;
  } else {
    base = place_(IMAGE_AT, top);
  }
#else
  /* As above: an executable linked for fixed addresses is mapped there. */
  uint8_t *base = 0;
  if (eh->e_type == ET_EXEC) {
    if (mmap((void *)low, top - low, PROT_READ | PROT_WRITE | PROT_EXEC,
             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1,
             0) != (void *)low) {
      perror("mmap image where it was linked");
      exit(2);
    }
  } else {
    base = mmap(0, top, PROT_READ | PROT_WRITE | PROT_EXEC,
                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) {
      perror("mmap image");
      exit(2);
    }
  }
#endif
  Dyn *dyn = 0;
  for (int i = 0; i < eh->e_phnum; i++) {
    if (ph[i].p_type == PT_LOAD)
      memcpy(base + ph[i].p_vaddr, file + ph[i].p_offset, ph[i].p_filesz);
    if (ph[i].p_type == PT_DYNAMIC) dyn = (Dyn *)(base + ph[i].p_vaddr);
  }
  uint64_t rela = 0, relasz = 0, rel = 0, relsz = 0, relr = 0, relrsz = 0,
           jmprel = 0, pltrelsz = 0, pltrel = DT_RELA, symtab = 0, strtab = 0;
#ifdef MACHINE_MIPS_GOT
  uint64_t got = 0, got_local = 0, got_symbols = 0, got_first = 0;
#endif
  for (; dyn && dyn->d_tag != DT_NULL; dyn++) {
    if (dyn->d_tag == DT_RELA) rela = dyn->d_un.d_ptr;
    if (dyn->d_tag == DT_RELASZ) relasz = dyn->d_un.d_val;
    if (dyn->d_tag == DT_REL) rel = dyn->d_un.d_ptr;
    if (dyn->d_tag == DT_RELSZ) relsz = dyn->d_un.d_val;
    if (dyn->d_tag == DT_JMPREL) jmprel = dyn->d_un.d_ptr;
    if (dyn->d_tag == DT_PLTRELSZ) pltrelsz = dyn->d_un.d_val;
    if (dyn->d_tag == DT_PLTREL) pltrel = dyn->d_un.d_val;
    if (dyn->d_tag == DT_SYMTAB) symtab = dyn->d_un.d_ptr;
    if (dyn->d_tag == DT_STRTAB) strtab = dyn->d_un.d_ptr;
#ifdef MACHINE_MIPS_GOT
    if (dyn->d_tag == DT_PLTGOT) got = dyn->d_un.d_ptr;
    if (dyn->d_tag == 0x7000000a) got_local = dyn->d_un.d_val;
    if (dyn->d_tag == 0x70000011) got_symbols = dyn->d_un.d_val;
    if (dyn->d_tag == 0x70000013) got_first = dyn->d_un.d_val;
#endif
    if (dyn->d_tag == 36 /* DT_RELR */) relr = dyn->d_un.d_ptr;
    if (dyn->d_tag == 35 /* DT_RELRSZ */) relrsz = dyn->d_un.d_val;
  }
  /* The tables with addends, then those without: each the image's own and
     the one of its calls. */
  for (int pass = 0; pass < 2; pass++) {
    const int with = pass ? pltrel == DT_RELA : 1;
    uint64_t at = pass ? jmprel : rela, bytes = pass ? pltrelsz : relasz;
    for (uint64_t i = 0; with && i < bytes / sizeof(Rela); i++) {
      Rela *r = (Rela *)(base + at) + i;
      relocate_(base, r->r_offset, r->r_info, 1, r->r_addend, symtab, strtab);
    }
    const int without = pass ? pltrel == DT_REL : 1;
    at = pass ? jmprel : rel;
    bytes = pass ? pltrelsz : relsz;
    for (uint64_t i = 0; without && i < bytes / sizeof(Rel); i++) {
      Rel *r = (Rel *)(base + at) + i;
      relocate_(base, r->r_offset, r->r_info, 0, 0, symtab, strtab);
    }
  }
#ifdef MACHINE_MIPS_GOT
  /* The entries after the two the loader keeps move with the image; the
     rest are the addresses of the dynamic symbols from got_first on. */
  if (got && symtab) {
    word_t *entry = (word_t *)(base + got);
    for (uint64_t i = 2; i < got_local; i++)
      entry[i] += (word_t)(uint64_t)base;
    for (uint64_t i = got_first; i < got_symbols; i++) {
      Sym *sym = (Sym *)(base + symtab) + i;
      word_t *slot = &entry[got_local + i - got_first];
      const char *name = strtab ? (char *)base + strtab + sym->st_name : "";
      if (sym->st_shndx != SHN_UNDEF)
        *slot = (word_t)((uint64_t)base + sym->st_value);
      else if (!strcmp(name, "__stack_chk_guard"))
        *slot = (word_t)GUARD_AT;
      else if (!strcmp(name, "__stack_chk_fail"))
        *slot = (word_t)FAIL_AT;
      else
        *slot = (word_t)(FAIL_AT + 0x1000);
    }
  }
#endif
  /* Relative relocations packed as addresses and bitmaps of the words
     after them. */
  word_t *where = 0;
  for (uint64_t i = 0; i < relrsz / sizeof(word_t); i++) {
    word_t e = ((word_t *)(base + relr))[i];
    if (!(e & 1)) {
      where = (word_t *)(base + e);
      *where++ += (word_t)(uint64_t)base;
    } else {
      for (int b = 0; (e >>= 1) != 0; b++)
        if (e & 1) where[b] += (word_t)(uint64_t)base;
      where += 8 * sizeof(word_t) - 1;
    }
  }
  BASE_ = (uint64_t)base;
  return top;
}

struct record {
  uint32_t status, has_result;
  uint64_t result, other, hash;
  /* The machine's second result register; whether the text returned a
     value of two registers. */
  uint64_t second;
  uint32_t wide, unused;
};

static uint64_t hash_arena(void) {
  uint64_t h = 1469598103934665603ULL;
  for (unsigned i = 0; i < ARENA_SIZE; i++)
    h = (h ^ arena_[i]) * 1099511628211ULL;
  return h;
}

/* The arguments and the memory of one trial: small numbers, pointers into
   the arena, and words that are again one or the other. */
static void make_state(unsigned fn, unsigned trial, uint64_t args[16]) {
  rng_ = 0x9E3779B97F4A7C15ULL ^ ((uint64_t)table_[fn].addr << 20) ^
         (trial * 0x100000001B3ULL + 1);
  for (int i = 0; i < 8; i++) next_();
  uint64_t *words = (uint64_t *)pristine_;
  unsigned style = next_() % 3;
  for (unsigned i = 0; i < ARENA_SIZE / 8; i++) {
    uint64_t r = next_(), k = r % 10;
    uint64_t inside = (uint64_t)arena_ + (((r >> 8) % (ARENA_SIZE / 2)) & ~7ULL);
    if (style == 2) words[i] = next_();
    else if (k < 4) words[i] = (r >> 8) % 256;
    else if (k < 6) words[i] = inside;
    else if (k < 8) words[i] = next_();
    else if (k < 9) words[i] = 0;
    else words[i] = (r >> 8) % 5 - 2;
  }
  memset(args, 0, 16 * sizeof *args);
  /* Floating arguments: numbers of every kind a function may meet, most
     of them small enough for every integer to hold their integer part. */
  static const double picks[] = {0.0,   -0.0,  1.0,    -1.0,     0.5,   -0.5,
                                 1.5,   -2.5,  2.0,    3.0,      10.0,  -7.25,
                                 100.125, 1e-3, 65536.0, 4503599627370496.0,
                                 0x1p-1060, 1e300, -1e300};
  for (int i = 0; i < 8; i++) {
    uint64_t r = next_();
    double d;
    switch (r % 8) {
    case 0: case 1: case 2: d = picks[(r >> 8) % (sizeof picks / sizeof *picks)]; break;
    case 3: case 4: d = (double)((int64_t)((r >> 8) % 2001) - 1000) / 8.0; break;
    case 5: d = (double)(int32_t)(r >> 16); break;
    case 6: d = (r >> 8) % 3 == 0 ? __builtin_nan("") : (r >> 8) % 3 == 1 ? __builtin_inf() : -__builtin_inf(); break;
    default: d = (double)(r >> 11) * 0x1p-53 * 200.0 - 100.0; break;
    }
    __builtin_memcpy(&float_args_[i], &d, 8);
  }
  for (int i = 0; i < ARGUMENTS; i++) {
    uint64_t r = next_();
    uint64_t inside = (uint64_t)arena_ + (((r >> 8) % (ARENA_SIZE / 2)) & ~7ULL);
    switch (r % 8) {
    case 0: case 1: case 2: args[i] = inside; break;
    case 3: case 4: args[i] = (r >> 8) % 40; break;
    case 5: args[i] = (r >> 8) % 7 - 3; break;
    case 6: args[i] = (uint32_t)(r >> 8); break;
    default: args[i] = (r >> 8) % 3 ? 0x7fffffffULL + (r >> 40) % 3 : next_();
    }
  }
}

/* Leaves the process able to write to its result pipe, to return from and
   mask signals, to set the interval timer and to exit; under the emulator,
   which allocates as it translates, also to manage its memory. */
static void confine(void) {
  static const int allowed[] = {
      __NR_rt_sigreturn, __NR_rt_sigprocmask, __NR_setitimer, __NR_exit_group,
#ifdef EMULATED
      __NR_mmap, __NR_munmap, __NR_mprotect, __NR_madvise, __NR_brk,
      __NR_futex,
#endif
  };
  enum { COUNT = sizeof allowed / sizeof *allowed };
  struct rlimit none = {0, 0};
  setrlimit(RLIMIT_CORE, &none);
  struct sock_filter filter[10 + 2 * COUNT] = {
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
      /* A write, to the result pipe only. */
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_write, 0, 4),
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
               offsetof(struct seccomp_data, args[0])),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, RESULT_FD, 1, 0),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
  };
  unsigned length = 9;
  for (unsigned i = 0; i < COUNT; i++) {
    filter[length++] = (struct sock_filter)BPF_JUMP(
        BPF_JMP | BPF_JEQ | BPF_K, allowed[i], 0, 1);
    filter[length++] =
        (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
  }
  filter[length++] =
      (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
  struct sock_fprog program = {length, filter};
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
      prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program))
    _exit(4);
}

struct job {
  unsigned fn, trials;
  int machine;
};

/* One trial of one side: the machine code or the text, called with args,
   its result in rec. */
struct trial_ {
  unsigned fn;
  int machine;
  uint64_t *args;
  struct record *rec;
};
static void run_trial_(void *given) {
  struct trial_ *trial = given;
  const unsigned fn = trial->fn;
  uint64_t *args = trial->args;
  struct record *rec = trial->rec;
  static uint64_t out[3];
  if (trial->machine) {
#ifdef EMULATED
    passes_floats_ = 1;
    const int why = emulate_(BASE_ + table_[fn].addr, args, out);
    passes_floats_ = 0;
    if (why) {
      why_ = why;
      siglongjmp(env_, 1);
    }
#else
    passes_floats_ = 1;
    machine_call(BASE_ + table_[fn].addr, args, out);
    passes_floats_ = 0;
#endif
    rec->result = out[0];
    rec->other = out[2];
    rec->second = out[1];
  } else {
    rec->result = table_[fn].text(@TEXT_ARGUMENTS@);
    rec->wide = wide_result_;
  }
}

static void run_side(void *given) {
  const struct job *job = given;
  const unsigned fn = job->fn;
  const int machine = job->machine;
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_signal;
  sa.sa_flags = SA_NODEFER | SA_ONSTACK;
  static uint8_t altstack[1 << 16];
  stack_t ss = {.ss_sp = altstack, .ss_size = sizeof altstack};
  sigaltstack(&ss, 0);
  int sigs[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGALRM, SIGTRAP};
  for (unsigned i = 0; i < sizeof sigs / sizeof *sigs; i++)
    sigaction(sigs[i], &sa, 0);
  confine();
  for (unsigned t = 0; t < job->trials; t++) {
    uint64_t args[16];
    make_state(fn, t, args);
    memcpy(arena_, pristine_, ARENA_SIZE);
    reset_thread_block_();
    struct record rec = {0, 0, 0, 0, 0, 0, 0, 0};
    has_result_ = 0;
    wide_result_ = 0;
    why_ = 0;
    struct trial_ trial = {fn, machine, args, &rec};
#ifndef EMULATED
    memset(trial_stack_, 0, TRIAL_STACK_SIZE);
#endif
    struct itimerval tv = {{0, 0}, {0, 30000}}, off = {{0, 0}, {0, 0}};
    if (sigsetjmp(env_, 1) == 0) {
      setitimer(ITIMER_REAL, &tv, 0);
#ifdef EMULATED
      run_trial_(&trial);
#else
      on_stack_(run_trial_, &trial, trial_stack_ + TRIAL_STACK_SIZE - 64);
#endif
      setitimer(ITIMER_REAL, &off, 0);
      rec.has_result = machine ? 1 : has_result_;
    } else {
      setitimer(ITIMER_REAL, &off, 0);
      rec.status = why_;
    }
    rec.hash = hash_arena();
    if (write(RESULT_FD, &rec, sizeof rec) != sizeof rec) _exit(3);
  }
  _exit(0);
}

/* Whether a and b are NaNs of the same format with the same bits around
   them: a machine and the host may make different NaNs. */
static int both_nan_(uint64_t a, uint64_t b) {
  const uint64_t exponent = 0x7ff0000000000000ULL;
  if ((a & exponent) == exponent && (a << 12) && (b & exponent) == exponent &&
      (b << 12))
    return 1;
  const uint32_t narrow = 0x7f800000u;
  return (a >> 32) == (b >> 32) && ((uint32_t)a & narrow) == narrow &&
         ((uint32_t)a << 9) && ((uint32_t)b & narrow) == narrow &&
         ((uint32_t)b << 9);
}

/* Whether both results are addresses of a stack: one left in the result
   register differs with the frames below it. */
static int both_on_a_stack(uint64_t a, uint64_t b) {
#ifdef EMULATED
  int on[2];
  uint64_t v[2] = {a, b};
  for (int i = 0; i < 2; i++)
    on[i] = (v[i] >= CODE_STACK_AT && v[i] < CODE_STACK_AT + CODE_STACK_SIZE) ||
            (v[i] >= TEXT_STACK_AT && v[i] < TEXT_STACK_AT + TEXT_STACK_SIZE);
  return on[0] && on[1];
#else
  return (a >> 40) == (b >> 40) && (a >> 40) >= 0x7f;
#endif
}

int main(int argc, char **argv) {
  /* The addresses the system picks are the same in every run: a trial whose
     path depends on an address, as of the arena or of the image, takes the
     same path each time. Where the system does not let the run say so, it
     runs as it is. */
  const int persona = personality(0xffffffff);
  if (persona != -1 && !(persona & ADDR_NO_RANDOMIZE) &&
      personality(persona | ADDR_NO_RANDOMIZE) != -1)
    execv("/proc/self/exe", argv);
  unsigned trials = argc > 2 ? atoi(argv[2]) : 16;
  if (trials > 256) trials = 256;
  uint64_t image_size = map_image(argv[1]);
#ifdef EMULATED
  arena_ = place_(ARENA_AT, ARENA_SIZE);
#else
  (void)image_size;
  arena_ = mmap(0, ARENA_SIZE, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
  pristine_ = mmap(0, ARENA_SIZE, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#ifdef EMULATED
  open_emulator(image_size);
#else
  map_trial_stack_();
#endif
  unsigned bad = 0, compared = 0, completed = 0, stack_only = 0, alive = 0;
  unsigned out_of_time = 0, unguarded = 0, elsewhere = 0, unwritten = 0;
  unsigned trapped = 0, emulator_faults = 0, other_bytes = 0;
  for (unsigned fn = 0; fn < count_; fn++) {
    static struct record recs[2][256];
    unsigned got[2] = {0, 0};
    int refused = 0;
    for (int side = 0; side < 2; side++) {
      int p[2];
      if (pipe(p)) return 2;
      fflush(stdout);
      pid_t pid = fork();
      if (pid == 0) {
        struct job job = {fn, trials, side == 0};
        /* Only the result pipe stays open. */
        if (dup2(p[1], RESULT_FD) != RESULT_FD) _exit(4);
        if (syscall(__NR_close_range, 0, RESULT_FD - 1, 0) ||
            syscall(__NR_close_range, RESULT_FD + 1, ~0U, 0))
          for (int fd = 0; fd < 4096; fd++)
            if (fd != RESULT_FD) close(fd);
#ifdef EMULATED
        /* What the text keeps in its frame, the code it calls reads. */
        if (side == 1)
          on_stack_(run_side, &job,
                    (void *)(TEXT_STACK_AT + TEXT_STACK_SIZE - 0x100));
#endif
        run_side(&job);
      }
      close(p[1]);
      size_t have = 0;
      ssize_t n;
      while ((n = read(p[0], (char *)recs[side] + have,
                       sizeof recs[side] - have)) > 0)
        have += n;
      close(p[0]);
      got[side] = have / sizeof(struct record);
      int status = 0;
      waitpid(pid, &status, 0);
      if (WIFEXITED(status) && WEXITSTATUS(status) == 4) refused = 1;
      if (WIFEXITED(status) && WEXITSTATUS(status) == 5) refused = 2;
      if (WIFSIGNALED(status) && WTERMSIG(status) == SIGSYS) refused = 3;
    }
#ifdef MACHINE_TOLERATES_EMULATOR_FAULTS
    /* The emulator's own fault in one function is counted; the function
       is not compared. */
    if (refused == 2) {
      emulator_faults++;
      continue;
    }
#endif
    if (refused) {
      printf(refused == 1 ? "REFUSED the filter that confines the image's "
                            "code could not be installed\n"
             : refused == 2 ? "REFUSED the emulator faulted at 0x%lx\n"
                            : "REFUSED the filter stopped a call the run "
                              "needs at 0x%lx\n",
             (unsigned long)table_[fn].addr);
      return 3;
    }
    int reported = 0;
    unsigned good = 0;
    unsigned long at = (unsigned long)table_[fn].addr;
    for (unsigned t = 0; t < trials; t++) {
      if (t >= got[0] || t >= got[1]) {
        if (!reported++)
          printf("MISMATCH 0x%lx trial %u: one side stopped early (machine "
                 "code %u results, text %u)\n", at, t, got[0], got[1]);
        break;
      }
      struct record *a = &recs[0][t], *b = &recs[1][t];
      /* A result narrower than its register is compared as wide as it is. */
      const uint64_t whole = a->result;
      a->result &= table_[fn].result;
      b->result &= table_[fn].result;
      compared++;
      if (a->status == OUT_OF_TIME || b->status == OUT_OF_TIME) {
        out_of_time++;
        continue;
      }
      /* A trap the text leaves out, in the code or in what the text
         called. */
      if (a->status == TRAPPED || b->status == TRAPPED) {
        trapped++;
        continue;
      }
      /* The text keeps no return address for a store to overwrite. */
      if (a->status == RETURNED_ELSEWHERE) {
        elsewhere++;
        continue;
      }
      /* Where the machine code finds its guard broken, a text that leaves
         the stack protector out goes on. */
      if (table_[fn].unguarded && a->status == GUARD_BROKEN &&
          b->status != GUARD_BROKEN) {
        unguarded++;
        continue;
      }
      const char *what = 0;
      if (a->status != b->status)
        what = a->status && b->status
                   ? "the machine code and the text stop for different reasons"
               : a->status ? "the machine code faults, the text does not"
                           : "the text faults, the machine code does not";
      else if (a->status == 0 && a->hash != b->hash)
        what = "memory differs";
      else if (a->status == 0 && b->has_result &&
               (b->wide ? PAIR_(a->result, a->second) : a->result) !=
                   b->result &&
               (b->wide || (a->other != b->result &&
                            !both_nan_(a->other, b->result)))) {
        if (!b->wide && both_on_a_stack(a->result, b->result)) {
          stack_only++;
          continue;
        }
#ifdef RESULT_IN_FIRST_ARGUMENT
        /* The text leaves through another function and returns what that
           one does. Where the machine code comes back with the register
           as the first argument was passed in it, that function wrote no
           result there, and the register holds nothing the text speaks
           of. */
        if (b->has_result == 2) {
          uint64_t args[16];
          make_state(fn, t, args);
          if (whole == args[0]) {
            unwritten++;
            continue;
          }
        }
#endif
        what = "the result differs";
      }
      if (a->status == 0 && b->status == 0 && !what) {
        good++;
        if (b->has_result && !b->wide && whole != a->result) other_bytes++;
      }
      if (what && !reported++) {
        uint64_t args[16];
        make_state(fn, t, args);
        printf("MISMATCH 0x%lx trial %u: %s; machine code status %u result "
               "0x%lx float 0x%lx, text status %u result 0x%lx%s; arguments",
               at, t, what, a->status,
               (unsigned long)(b->wide ? PAIR_(a->result, a->second)
                                       : a->result),
               (unsigned long)a->other, b->status, (unsigned long)b->result,
               b->has_result ? "" : " (none)");
        for (int i = 0; i < ARGUMENTS; i++) {
          uint64_t v = args[i];
          if (v >= (uint64_t)arena_ && v < (uint64_t)arena_ + ARENA_SIZE)
            printf(" arena+0x%lx", (unsigned long)(v - (uint64_t)arena_));
          else
            printf(" 0x%lx", (unsigned long)v);
        }
        printf("\n");
      }
    }
    completed += good;
    if (good) alive++;
    if (reported) bad++;
  }
  printf("SUMMARY functions run %u, with a trial completed on both sides %u, "
         "disagreeing %u; trials compared %u, completed on both sides %u, "
         "differing only in a stack address %u, with something else in "
         "the bytes beside a narrow result %u; not compared: out of time "
         "%u, a broken guard the text leaves out %u, a return through an "
         "overwritten address %u, a result the function jumped to did not "
         "write %u, a trap the text leaves out %u; functions the emulator "
         "itself faulted in %u\n",
         count_, alive, bad, compared, completed, stack_only, other_bytes,
         out_of_time, unguarded, elsewhere, unwritten, trapped, emulator_faults);
  return bad != 0;
}
"""


def tool(command):
    """The output of a tool, or None when it is missing or fails."""
    try:
        done = subprocess.run(command, capture_output=True, text=True,
                              errors="replace", check=False)
    except OSError:
        return None
    return done.stdout if done.returncode == 0 else None


def read_elf(path):
    """The machine of an ELF image as (machine number, bits of an address),
    or None, and for each symbol it imports the slot the loader binds to
    it."""
    with open(path, "rb") as source:
        data = source.read()
    if data[:4] != b"\x7fELF" or data[4] not in (1, 2) or \
            data[5] not in (1, 2):
        return None, {}
    wide = data[4] == 2
    order = "<" if data[5] == 1 else ">"
    word = "Q" if wide else "I"
    number = struct.unpack_from(order + "H", data, 18)[0]
    machine = (number, 64 if wide else 32)
    if order == ">":
        machine += ("big-endian",)
    table = struct.unpack_from(order + word, data, 32 if wide else 28)[0]
    entry, count = struct.unpack_from(order + "HH", data, 54 if wide else 42)
    loads, dynamic = [], None
    for index in range(count):
        at_header = table + index * entry
        if wide:
            kind, _, offset, address, _, size = struct.unpack_from(
                order + "IIQQQQ", data, at_header)
        else:
            kind, offset, address, _, size = struct.unpack_from(
                order + "IIIII", data, at_header)
        if kind == 1:
            loads.append((address, offset, size))
        elif kind == 2:
            dynamic = (offset, size)

    def at(address):
        for start, offset, size in loads:
            if start <= address < start + size:
                return offset + address - start
        return None

    tags = {}
    if dynamic:
        step = 16 if wide else 8
        for offset in range(dynamic[0], dynamic[0] + dynamic[1] - step + 1,
                            step):
            tag, value = struct.unpack_from(
                order + ("qQ" if wide else "iI"), data, offset)
            if tag == 0:
                break
            tags.setdefault(tag, value)
    symbols, strings = at(tags.get(6, -1)), at(tags.get(5, -1))
    known = MACHINES.get(machine)
    slots = {}
    if symbols is None or strings is None or not known:
        return machine, slots
    # A machine whose text is only compiled has no relocation types here.
    call_slot = known.relocations[2] if known.relocations else None
    symbol_size = 24 if wide else 16
    # The relocations of data, with addends and without, then those of
    # calls: a slot of data is the one a read of the import's address goes
    # through. Tags: DT_RELA 7 and its size 8, DT_REL 17 and 18, DT_JMPREL
    # 23 and its size 2, DT_PLTREL 20 naming the kind of the last.
    # A MIPS image binds the entries of its global offset table from a
    # given one on to the dynamic symbols from a given one on, in order.
    if number == 8 and 0x70000013 in tags and tags.get(3) is not None:
        first, local = tags[0x70000013], tags.get(0x7000000a, 0)
        each = 8 if wide else 4
        for index in range(first, tags.get(0x70000011, first)):
            if wide:
                name_at, _, _, section = struct.unpack_from(
                    order + "IBBH", data, symbols + index * symbol_size)
            else:
                name_at, _, _, _, _, section = struct.unpack_from(
                    order + "IIIBBH", data, symbols + index * symbol_size)
            if section:
                continue
            end = data.index(b"\0", strings + name_at)
            slots[data[strings + name_at:end].decode("latin-1")] = \
                tags[3] + (local + index - first) * each
    tables = [(tags.get(7), tags.get(8, 0), True),
              (tags.get(17), tags.get(18, 0), False),
              (tags.get(23), tags.get(2, 0), tags.get(20, 7) == 7)]
    for where, size, with_addend in tables:
        offset = at(where) if where is not None else None
        if offset is None:
            continue
        step = (24 if wide else 12) if with_addend else (16 if wide else 8)
        for entry_at in range(offset, offset + size - step + 1, step):
            slot, info = struct.unpack_from(order + word * 2, data, entry_at)
            addend = struct.unpack_from(
                order + word.lower(), data,
                entry_at + step - (8 if wide else 4))[0] if with_addend else 0
            symbol = info >> 32 if wide else info >> 8
            kind = info & 0xffffffff if wide else info & 0xff
            if number == 8 and wide:
                # A 64-bit MIPS relocation keeps its symbol in the low half
                # of its info and its type in the top byte.
                symbol, kind = info & 0xffffffff, info >> 56
            if not symbol or addend:
                continue
            if wide:
                name_at, _, _, section = struct.unpack_from(
                    order + "IBBH", data, symbols + symbol * symbol_size)
            else:
                name_at, _, _, _, _, section = struct.unpack_from(
                    order + "IIIBBH", data, symbols + symbol * symbol_size)
            if section:
                continue
            end = data.index(b"\0", strings + name_at)
            name = data[strings + name_at:end].decode("latin-1")
            if kind == call_slot:
                slots.setdefault(name, slot)
            else:
                slots[name] = slot
    return machine, slots


def mips_one_register_doubles(path):
    """Whether a 32-bit MIPS image's floating ABI, as its .MIPS.abiflags
    says, keeps a double in one floating register (FR=1): FPXX, which means
    the same under either mode, and FP64."""
    with open(path, "rb") as source:
        data = source.read()
    if data[:4] != b"\x7fELF" or data[4] != 1 or \
            struct.unpack_from("<H" if data[5] == 1 else ">H", data,
                               18)[0] != 8:
        return False
    order = "<" if data[5] == 1 else ">"
    table = struct.unpack_from(order + "I", data, 32)[0]
    entry, count = struct.unpack_from(order + "HH", data, 46)
    for index in range(count):
        kind, offset = struct.unpack_from(order + "I8xI", data,
                                          table + index * entry + 4)
        if kind == 0x7000002a:  # SHT_MIPS_ABIFLAGS
            return data[offset + 7] in (5, 6, 7)
    return False


def thumb_functions(path):
    """The addresses of the functions of Thumb code a 32-bit ARM ELF image
    has symbols for, ascending: such a symbol's value has its lowest bit
    set. Empty for any other image."""
    with open(path, "rb") as source:
        data = source.read()
    if data[:6] != b"\x7fELF\x01\x01" or \
            struct.unpack_from("<H", data, 18)[0] != 40:
        return []
    table = struct.unpack_from("<I", data, 32)[0]
    entry, count = struct.unpack_from("<HH", data, 46)
    found = set()
    for index in range(count):
        kind, _, _, offset, size, _, _, _, each = struct.unpack_from(
            "<IIIIIIIII", data, table + index * entry + 4)
        # A symbol table, of the file or of what it exports.
        if kind not in (2, 11) or each < 16:
            continue
        for at in range(offset, offset + size - 15, each):
            _, value, _, info, _, _ = struct.unpack_from("<IIIBBH", data, at)
            if info & 0xf == 2 and value & 1:
                found.add(value & ~1)
    return sorted(found)


def module_address(path):
    """The address a 64-bit PowerPC ELF image's code keeps in r2: 0x8000
    past the start of its .got section. Zero for any other image."""
    with open(path, "rb") as source:
        data = source.read()
    if data[:5] != b"\x7fELF\x02" or data[5] not in (1, 2):
        return 0
    order = "<" if data[5] == 1 else ">"
    if struct.unpack_from(order + "H", data, 18)[0] != 21:
        return 0
    table = struct.unpack_from(order + "Q", data, 40)[0]
    entry, count, names = struct.unpack_from(order + "HHH", data, 58)
    if not table or names >= count:
        return 0
    strings = struct.unpack_from(order + "Q", data,
                                 table + names * entry + 24)[0]
    for index in range(count):
        name_at = struct.unpack_from(order + "I", data,
                                     table + index * entry)[0]
        end = data.index(b"\0", strings + name_at)
        if data[strings + name_at:end] == b".got":
            return struct.unpack_from(order + "Q", data,
                                      table + index * entry + 16)[0] + 0x8000
    return 0


def image_names(image, funcs, text):
    """Names the text may call: function name -> entry, and the imports."""
    names = {f.name: f.addr for f in funcs}
    imports = set()
    if open(image, "rb").read(4) == b"\x7fELF":
        for line in (tool(["nm", "-D", "--undefined-only", image]) or
                     "").split("\n"):
            if line.split():
                imports.add(line.split()[-1].split("@")[0])
        # A symbol the image defines and reaches through its own stubs.
        for line in (tool(["nm", "-D", "--defined-only", image]) or
                     "").split("\n"):
            parts = line.split()
            if len(parts) == 3 and parts[1] in "TtWwiV":
                name = parts[2].split("@")[0]
                names.setdefault(name, int(parts[0], 16))
                imports.discard(name)
    # A function the text leaves out is still there to call.
    for m in re.finditer(r"^// (.+) at 0x([0-9A-Fa-f]+) is left out", text,
                         re.M):
        names.setdefault(m.group(1), int(m.group(2), 16))
    return names, imports


# The operations on 16-byte registers the prelude defines, by the name the
# text gives them: how many operands each takes, and what follows them.
PACKED_ONE = ["sqrt", "floor", "ceil"]
PACKED_TWO = ["add", "sub", "mul", "div", "min", "max"]
PACKED_THREE = ["fmadd", "fmsub", "fnmadd", "fnmsub"]
PREDICATES = ["eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord"]


def packed_operations():
    """The name of each, its parameters and the function it is."""
    packed = {}
    for form in ("ps", "pd"):
        for names, count in ((PACKED_ONE, 1), (PACKED_TWO, 2),
                             (PACKED_THREE, 3)):
            for name in names:
                packed["_mm_%s_%s" % (name, form)] = (count, "%s_%s_" % (
                    name, form), "")
        packed["_mm_round_" + form] = (2, "round_%s_" % form, "")
        packed["_mm_cmp_" + form] = (3, "cmp_%s_" % form, "")
        for value, name in enumerate(PREDICATES):
            packed["_mm_cmp%s_%s" % (name, form)] = (
                2, "cmp_%s_" % form, str(value))
    for name in ("cvtepi32_ps", "cvtepi32_pd", "cvtps_pd", "cvtpd_ps",
                 "cvttps_epi32", "cvttpd_epi32"):
        packed["_mm_" + name] = (1, name + "_", "")
    return packed


PACKED = packed_operations()


def prelude_text(machine):
    """The prelude for the text of an image of the machine."""
    odd = [bits for bits in range(24, 8 * WIDEST_VALUE + 8, 8)
           if bits not in (32, 64, 128)]
    typedefs = "\n".join(
        "typedef %s__int128 %s;" % (sign, ", ".join(
            "%sint%d_t" % (prefix, bits) for bits in odd))
        for sign, prefix in (("unsigned ", "u"), ("", "")))
    operations = []
    for name, (count, function, last) in sorted(PACKED.items()):
        operands = ["a", "b", "c"][:count]
        operations.append("#define %s(%s) %s(%s)" % (
            name, ", ".join(operands), function,
            ", ".join((operands + ["0", "0"])[:2] +
                      [last or (operands + ["0", "0"])[2]])))
    return (PRELUDE.replace("@WORD@", machine.word)
                   .replace("@FLOAT_BOX@", "0x%x" % machine.float_box)
                   .replace("@ODD_WIDTHS@", typedefs)) + \
        "\n".join(operations) + "\n"


def compile_check(compiler, funcs, texts, work, machine):
    """Compiles every function without generating code; errors by function."""
    prelude = prelude_text(machine)
    path = os.path.join(work, "all.c")
    declared = set()
    for f in funcs:
        declared |= f.called
    lines = []
    for name in sorted(declared):
        if not name.startswith("="):
            lines.append("uint64_t %s(...);" % name)
        elif name[1:] not in declared:
            lines.append("extern uint64_t %s;" % name[1:])
    head = prelude + "\n".join(lines) + "\n"
    owner = [-1] * (head.count("\n") + 1)
    with open(path, "w") as out:
        out.write(head)
        for index, text in enumerate(texts):
            out.write(text)
            owner += [index] * text.count("\n")
    try:
        done = subprocess.run(
            [compiler, "-std=gnu2x", "-fsyntax-only", "-fpermissive", "-w",
             "-fmax-errors=0", path],
            capture_output=True, text=True, errors="replace", check=False)
    except OSError:
        return None, None
    kinds = collections.Counter()
    errors = collections.defaultdict(list)
    for line in done.stderr.split("\n"):
        m = re.match(r"^[^:]+:(\d+):\d+: error: (.*)$", line)
        if not m:
            continue
        number = int(m.group(1))
        index = owner[number] if number < len(owner) else -1
        kinds[re.sub("['\u2018][^'\u2019]*['\u2019]", "'...'",
                     m.group(2))] += 1
        errors[index].append(m.group(2))
    return kinds, errors


def choose(funcs, texts, names, broken, only, machine):
    """The functions the run check covers, and why the others are not."""
    # Where each argument goes is not said by a call of a function that takes
    # some on the stack or in floating registers, and nothing is known of
    # what a function the text leaves out takes.
    apart = {f.addr for f in funcs
             if f.facts["incoming"] or any(
                 machine.is_vector(param.strip().split(" ")[-1])
                 for param in f.params.split(","))}
    left_out = set(names.values()) - {f.addr for f in funcs}
    chosen, tally = [], collections.Counter()
    for index, f in enumerate(funcs):
        calls = set(int(m, 16) for m in
                    re.findall(r"CALL[NW]_\(0x([0-9a-f]+)ULL", texts[index]))
        if calls & apart:
            f.facts["stack_arguments"] += 1
        if calls & left_out:
            f.facts["calls_left_out"] += 1
        if only is not None and f.addr != only:
            continue
        why = "does not compile" if index in broken else next(
            (key for key in REASONS if f.facts[key]), None)
        if why:
            tally[why] += 1
        else:
            chosen.append(index)
    return chosen, tally


def run_check(compiler, image, funcs, texts, chosen, work, trials, machine,
              emulator):
    """Builds and runs the side-by-side check; its exit status. The machine
    code runs in the emulator where emulator is given: the directories of
    its header and of its static libraries."""
    count = len(machine.arguments)
    harness = HARNESS
    for key, value in (
            ("REGISTERS", str(count)),
            ("STACK_WORDS", str(machine.stack)),
            ("TEXT_PARAMETERS", ", ".join(
                ["word_t"] * count +
                (["const word_t *"] if machine.stack else []) +
                (["const uint64_t *"] if machine.floats else []))),
            ("TEXT_ARGUMENTS", ", ".join(
                ["args[%d]" % n for n in range(count)] +
                (["(const word_t[]){%s}" % ", ".join(
                    "(word_t)args[%d]" % (count + n)
                    for n in range(machine.stack))]
                 if machine.stack else []) +
                (["float_args_"] if machine.floats else []))),
            ("FLOATS", str(len(machine.floats))),
            ("FLOAT_ARGUMENTS", ", ".join(machine.float_registers) or "0"),
            ("MACHINE", machine.emulator or ""),
            ("RELATIVE", str(machine.relocations[0])),
            ("DATA_SLOT", str(machine.relocations[1])),
            ("CALL_SLOT", str(machine.relocations[2])),
            ("ABSOLUTE", str(machine.relocations[3])),
            ("BITS", str(machine.bits)),
            ("MIPS_FR", "1" if mips_one_register_doubles(image) else "0"),
            ("THUMB", "".join("0x%x, " % a for a in thumb_functions(image))),
            ("MODULE", "0x%x" % module_address(image))):
        harness = harness.replace("@%s@" % key, value)
    source = os.path.join(work, "run.c")
    with open(source, "w") as out:
        out.write(prelude_text(machine)
                  .replace("extern uint64_t BASE_;", "")
                  .replace("extern int has_result_;", ""))
        out.write(harness)
        for index in chosen:
            out.write(texts[index].replace("uint64_t def_",
                                           "static uint64_t def_", 1))
        out.write("static const struct entry table_[] = {\n")
        for index in chosen:
            bytes_ = result_bytes(funcs[index], machine)
            out.write("  {0x%x, def_%x, %d, 0x%xULL},\n" % (
                funcs[index].addr, funcs[index].addr,
                any("stack protector is left out" in line
                    for line in funcs[index].body),
                (1 << 8 * (bytes_ or 8)) - 1))
        out.write("};\nstatic const unsigned count_ = %d;\n" % len(chosen))
    binary = os.path.join(work, "run")
    command = [compiler, "-D_GNU_SOURCE", "-std=gnu2x", "-O0", "-fwrapv",
               "-fno-strict-aliasing", "-fpermissive", "-w", "-o", binary,
               source]
    if emulator:
        include, libraries = emulator
        archives = sorted(os.path.join(libraries, name)
                          for name in os.listdir(libraries)
                          if name.endswith(".a"))
        # Position-independent, so that the low addresses stay free for
        # what the image's code and the text share.
        command += ["-DEMULATED", "-fPIE", "-pie", "-I", include,
                    "-Wl,--start-group"] + archives + [
                        "-Wl,--end-group", "-lpthread", "-lm"]
    try:
        built = subprocess.run(command, capture_output=True, text=True,
                               check=False)
    except OSError:
        print("run check: %s is not available" % compiler)
        return 2
    if built.returncode:
        print("run check: the harness did not compile:\n" +
              built.stderr[:3000])
        return 2
    done = subprocess.run([binary, image, str(trials)], capture_output=True,
                          text=True, errors="replace", check=False)
    with open(os.path.join(work, "run.log"), "w") as log:
        log.write(done.stdout + done.stderr)
    shown = 0
    for line in done.stdout.split("\n"):
        if line.startswith("MISMATCH"):
            shown += 1
            if shown <= 25:
                print(line[:400])
        elif line.startswith(("SUMMARY", "REFUSED")):
            print(line)
    if done.returncode not in (0, 1):
        print("run check: the harness stopped with status %d" %
              done.returncode)
        return 2
    return done.returncode


def main():
    parser = argparse.ArgumentParser(
        description="Check the text of neverd fast-decompile as C and, with "
                    "--run, against the image's machine code.")
    parser.add_argument("image", help="the image the text was written from")
    parser.add_argument("text", help="what neverd fast-decompile wrote")
    parser.add_argument("--work", help="directory for the generated C and "
                        "the log; a temporary one by default")
    parser.add_argument("--run", action="store_true",
                        help="also run each covered function beside its "
                        "machine code (an ELF image, on x86-64 Linux)")
    parser.add_argument("--emulate", action="store_true",
                        help="run the machine code of an x86-64 image in the "
                        "emulator too, as that of any other machine is")
    parser.add_argument("--unicorn-include", metavar="DIR",
                        help="the directory that holds unicorn/unicorn.h")
    parser.add_argument("--unicorn-lib", metavar="DIR",
                        help="the directory that holds Unicorn's static "
                        "libraries")
    parser.add_argument("--trials", type=int, default=24,
                        help="states each function is run on (default 24, "
                        "at most 256)")
    parser.add_argument("--only", help="run only the function at this "
                        "hexadecimal entry")
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"),
                        help="the C compiler (default $CC or cc)")
    args = parser.parse_args()

    with open(args.text, errors="replace") as source:
        text = source.read()
    funcs = parse(text)
    if not funcs:
        print("no function in the text")
        return 2
    is_elf = open(args.image, "rb").read(4) == b"\x7fELF"
    names, imports = image_names(args.image, funcs, text)
    number, slots = read_elf(args.image) if is_elf else (None, {})
    # A machine nothing is known of still has its text compiled.
    machine = X86_64_PE
    if is_elf:
        machine = MACHINES.get(number) or Machine(
            "another machine", [], bits=number[1] if number else 64)
    # The functions whose heading names the result's address first.
    takes = {f.addr for f in funcs if machine.result_address and
             f.params.split(",")[0].strip().split(" ")[-1] ==
             machine.result_address}
    # The argument registers each function's heading names, by their
    # place among the machine's.
    registers = {f.addr: [machine.arguments.index(name) for name in
                          (param.strip().split(" ")[-1]
                           for param in f.params.split(","))
                          if name in machine.arguments]
                 for f in funcs}
    results = {f.addr: f.result for f in funcs if result_bytes(f, machine)}
    texts = [transform(f, names, imports, machine, slots, takes, registers,
                       results) for f in funcs]
    print("functions in the text: %d (%s)" % (len(funcs), machine.name))

    with tempfile.TemporaryDirectory() as temporary:
        work = args.work or temporary
        os.makedirs(work, exist_ok=True)
        kinds, errors = compile_check(args.cc, funcs, texts, work, machine)
        if kinds is None:
            print("compile check: %s is not available" % args.cc)
            return 2
        broken = {index for index in errors if index >= 0}
        print("compile check: %d functions with errors, %d errors" %
              (len(broken), sum(kinds.values())))
        for message, count in kinds.most_common(12):
            print("  %6d  %s" % (count, message))
        for index in sorted(broken)[:8]:
            print("  0x%x %s: %s" % (funcs[index].addr, funcs[index].name[:40],
                                     errors[index][0][:100]))
        status = 1 if kinds else 0
        # What the run cannot see where both sides fault: a call that
        # passes less than the function called takes.
        short = argument_check(funcs)
        print("argument check: %d calls pass fewer arguments than the "
              "function called takes" % len(short))
        for line in short[:8]:
            print("  " + line[:120])
        if short:
            status = 1

        only = int(args.only, 16) if args.only else None
        chosen, tally = choose(funcs, texts, names, broken, only, machine)
        print("run check: %d functions covered; not covered: %s" % (
            len(chosen),
            ", ".join("%s %d" % item for item in tally.most_common()) or
            "none"))
        if args.run and chosen:
            if not is_elf or not machine.relocations or \
                    os.uname().machine != "x86_64" or \
                    not sys.platform.startswith("linux"):
                print("run check: needs an ELF image of a machine it knows, "
                      "on x86-64 Linux")
                return 2
            emulator = None
            if args.emulate or machine is not X86_64:
                if not (args.unicorn_include and args.unicorn_lib):
                    print("run check: the machine code of this image runs in "
                          "the emulator: give --unicorn-include and "
                          "--unicorn-lib")
                    return 2
                emulator = (args.unicorn_include, args.unicorn_lib)
            status = max(status, run_check(
                args.cc, args.image, funcs, texts, chosen, work,
                max(1, min(args.trials, 256)), machine, emulator))
    return status


if __name__ == "__main__":
    sys.exit(main())
