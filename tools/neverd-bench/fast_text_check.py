#!/usr/bin/env python3
"""Check the text of `neverd fast-decompile` as C and against the machine code.

    fast_text_check.py IMAGE TEXT [--work DIR] [--run] [--trials N]

TEXT is what `neverd fast-decompile IMAGE -o TEXT` wrote. Two checks:

1. Every function of the text is rewritten into C and compiled without
   generating code. The text is not meant to be compiled, so the rewrite
   supplies what it leaves out: declarations of registers, calls, the frame.
   What it does not supply is the text's own: a label nothing defines, a
   temporary used outside the block that defines it or defined twice, an
   unbalanced expression. Any compiler error is a defect of the text.

2. With --run, for an x86-64 ELF image on an x86-64 Linux host, each function
   the rewrite covers is compiled and run beside the function's own machine
   code, mapped from the image, on the same pseudo-random arguments and
   memory. Both must fault or not fault together, write the same memory and,
   where the text returns a value, return the same. A function the text calls
   runs as machine code on both sides, so the check covers what the text
   says a call is passed and what it says survives the call. Functions the
   rewrite does not cover are counted by reason: floating-point and vector
   code, strings, arguments on the stack, intrinsics, variadic functions.

Running code of the image is confined. Imports are left unresolved, so a call
of one faults. Each child process closes every descriptor but its result
pipe and installs a seccomp filter that allows writing to that pipe, the
signal mask and return, the interval timer and exit; anything else kills it.
The run check refuses to start where the filter cannot be installed.

Exit status: 0 when the text compiles and every function run agrees, 1 on a
compiler error or a disagreement, 2 when a tool is missing or fails.
"""

from __future__ import annotations

import argparse
import collections
import os
import re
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
FLAGS = {"cf", "pf", "af", "zf", "sf", "of", "df", "tf"}
SYSV = ["rdi", "rsi", "rdx", "rcx", "r8", "r9"]
WIN64 = ["rcx", "rdx", "r8", "r9"]
TOKEN = re.compile(r"[A-Za-z_][A-Za-z_0-9$.@]*")
STRING = re.compile(r'"(?:\\.|[^"\\])*"')
SLOT = r"(?:local_[0-9a-f]+|stack_[0-9a-f]+|return_address)"

# Why a function is not run, in the order the reasons are tried.
REASONS = (
    "intrinsic", "special", "jump_out", "left_by_call", "stack_arguments",
    "calls_left_out", "vector", "wide", "string", "incoming",
    "odd_parameter", "variadic", "deep_frame",
)


class Function:
    """One function of the text."""

    def __init__(self, addr, name, params, body):
        self.addr = addr
        self.name = name
        self.params = params
        self.body = body
        self.called = set()
        self.facts = collections.Counter()


def parse(text):
    """The functions of the text: a `// 0x<entry>` line, a heading, a body."""
    lines = text.split("\n")
    funcs, i = [], 0
    while i < len(lines):
        m = re.match(r"^// 0x([0-9A-Fa-f]+)$", lines[i])
        if not m or i + 2 >= len(lines) or lines[i + 2] != "{":
            i += 1
            continue
        header = lines[i + 1]
        # The parameter list is the heading's last parenthesized group.
        depth, cut = 0, 0
        for k in range(len(header) - 1, -1, -1):
            if header[k] == ")":
                depth += 1
            elif header[k] == "(":
                depth -= 1
                if depth == 0:
                    cut = k
                    break
        j = i + 3
        while j < len(lines) and lines[j] != "}":
            j += 1
        funcs.append(Function(int(m.group(1), 16), header[:cut],
                              header[cut + 1:-1], lines[i + 3:j]))
        i = j + 1
    return funcs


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


def transform(f, names, imports, argregs):
    """The function as C, with f.facts and f.called filled in."""
    strings = []

    def stash(m):
        strings.append(m.group(0))
        return "\x01%d\x01" % (len(strings) - 1)

    body = STRING.sub(stash, "\n".join(f.body))
    body = re.sub(r"//[^\n]*", "", body)
    facts = f.facts
    if strings:
        facts["string"] += 1

    # The frame slots the text declares, then every slot it names.
    slots = {}

    def declared(m):
        slots[m.group(2)] = m.group(1)
        return ""

    body = re.sub(r"^    (u?int\d+_t) (local_[0-9a-f]+);$", declared, body,
                  flags=re.M)
    for name in re.findall(r"\b%s\b" % SLOT, body):
        slots.setdefault(name, "uint8_t")
    body = re.sub(r"&(%s)\b" % SLOT, r"((uint64_t)&\1)", body)
    body = re.sub(r"&g_([0-9a-f]+)\b", r"(BASE_ + 0x\1ULL)", body)
    body = rewrite_calls_through_pointers(body)
    if "goto *" in body:
        facts["special"] += 1
        body = re.sub(r"goto \*([^;]+);", r"goto *(void *)(\1);", body)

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
        if tok in KEYWORDS or tok in TYPES or tok in ("BASE_", "CALLP_", "ULL",
                                                      "void"):
            pieces.append(tok)
            continue
        if WIDE.match(tok):
            facts["wide"] += 1
            pieces.append(tok)
            continue
        if tok in slots:
            if not tok.startswith("local_"):
                facts["incoming"] += 1
            pieces.append(tok)
            continue
        if re.fullmatch(r"v\d+|L_[0-9a-fA-F]+", tok):
            pieces.append(tok)
            continue
        sub = re.fullmatch(r"sub_([0-9A-Fa-f]+)", tok)
        if tok in names or sub:
            addr = names[tok] if tok in names else int(sub.group(1), 16)
            pieces.append(("CALL_(0x%xULL)" if after == "("
                           else "(BASE_ + 0x%xULL)") % addr)
            continue
        if re.fullmatch(r"g_[0-9a-f]+", tok):
            pieces.append("(*(uint64_t *)(BASE_ + 0x%sULL))" % tok[2:])
            continue
        clean = re.sub(r"[^A-Za-z0-9_]", "_", tok)
        if after == "(":
            if clean == "__left_by_call":
                facts["left_by_call"] += 1
            elif clean in ("__second_result", "__float_result"):
                pass
            elif clean.startswith("__") and tok not in imports:
                facts["intrinsic"] += 1
                f.called.add(clean)
            else:
                clean = "IMPORT_"
            pieces.append(clean)
            continue
        if clean == "__fs_base":
            pass
        elif clean.startswith("__"):
            facts["special"] += 1
            f.called.add("=" + clean)
        elif re.fullmatch(r"[xyz]mm\d+(_\d+)?|st\d|mxcsr\w*", clean):
            facts["vector"] += 1
            regs.add(clean)
        else:
            regs.add(clean)
        pieces.append(clean)
    pieces.append(body[last:])
    body = "".join(pieces)

    body = re.sub(r"CALL_\((0x[0-9a-f]+ULL)\)\(\)", r"CALLN_(\1)", body)
    body = re.sub(r"CALL_\((0x[0-9a-f]+ULL)\)\(", r"CALLN_(\1, ", body)
    # A jump to another function leaves with the registers as they are.
    body, jumps = re.subn(r"goto \(BASE_ \+ (0x[0-9a-f]+ULL)\);",
                          r"return CALLN_(\1);", body)
    if jumps:
        facts["jump_out"] += 1
    body = re.sub(r"\breturn ([^;]+);", r"return RETV(\1);", body)
    body = re.sub(r"\breturn\s*;", "return 0;", body)
    # A string stands for its address.
    body = re.sub(r"\x01(\d+)\x01",
                  lambda m: "((uint64_t)%s)" % strings[int(m.group(1))], body)

    head = ["uint64_t def_%x(%s)" % (
        f.addr, ", ".join("uint64_t " + r for r in argregs)), "{"]
    if "..." in f.params:
        facts["variadic"] += 1
    for param in f.params.split(","):
        name = param.strip().split(" ")[-1]
        if name and name != "..." and name not in argregs:
            facts["odd_parameter"] += 1
    for reg in sorted(regs - set(argregs)):
        kind = "uint64_t"
        if re.match(r"[xyz]mm", reg):
            kind = "uint128_t"
        elif reg in FLAGS:
            kind = "uint8_t"
        head.append("    %s %s = 0;" % (kind, reg))
    deepest = 0
    for name, kind in sorted(slots.items()):
        if name == "return_address":
            where = "ESP_"
        else:
            offset = int(name.split("_")[1], 16)
            if name.startswith("local_"):
                deepest = max(deepest, offset)
                where = "ESP_ - 0x%x" % offset
            else:
                where = "ESP_ + 0x%x" % offset
        head.append("#define %s (*(%s *)(%s))" % (name, kind, where))
    if slots:
        head.insert(2, "    uint8_t frame_[0x2000]; uint8_t *ESP_ = frame_ + "
                       "0x1c00; __builtin_memset(frame_, 0, sizeof frame_);")
        if deepest > 0x1b00:
            facts["deep_frame"] += 1
    tail = ["    return 0;", "}"] + ["#undef " + n for n in sorted(slots)]
    return "\n".join(head) + "\n" + body + "\n" + "\n".join(tail) + "\n"


PRELUDE = r"""
#include <stdint.h>
typedef unsigned __int128 uint128_t;
typedef __int128 int128_t;
/* Widths C has no type for: enough to compile; such functions are not run. */
typedef unsigned __int128 uint24_t, uint40_t, uint48_t, uint56_t, uint72_t,
    uint80_t, uint88_t, uint96_t, uint104_t, uint112_t, uint120_t, uint136_t,
    uint144_t, uint152_t, uint160_t, uint192_t, uint256_t, uint512_t;
typedef __int128 int24_t, int40_t, int48_t, int56_t, int80_t, int96_t,
    int256_t;
extern uint64_t BASE_;
extern int has_result_;
uint64_t call_native_(uint64_t target, uint64_t *args);
uint64_t second_result_();
uint64_t float_result_();
uint64_t import_(void);
#define RETV(x) (has_result_ = 1, (uint64_t)(x))
#define CALLN_(addr, ...) \
  call_native_(BASE_ + (addr), (uint64_t[16]){__VA_ARGS__})
#define CALLP_(x, ...) call_native_((uint64_t)(x), (uint64_t[16]){__VA_ARGS__})
#define IMPORT_(...) import_()
#define __left_by_call(x) 0
#define __second_result second_result_
#define __float_result float_result_
#define __fs_base ((uint64_t)__builtin_thread_pointer())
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
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

uint64_t BASE_;
int has_result_;
#define ARENA_SIZE 0x4000
#define RESULT_FD 3
static uint8_t *arena_, *pristine_;
static sigjmp_buf env_;
static volatile int why_;
static void on_signal(int sig) {
  why_ = sig == SIGALRM ? 2 : 1;
  siglongjmp(env_, 1);
}

/* Calls fn(args[0..5]) with every other register the text may name set to
   zero, as the text's own variables start; out gets rax, rdx and xmm0. */
void native_call(void *fn, uint64_t *args, uint64_t *out);
__asm__(".text\n.globl native_call\nnative_call:\n"
        " push %rbx\n push %rbp\n push %r12\n push %r13\n push %r14\n"
        " push %r15\n push %rdx\n"
        " mov %rdi,%r11\n mov %rsi,%r10\n"
        " mov 0(%r10),%rdi\n mov 8(%r10),%rsi\n mov 16(%r10),%rdx\n"
        " mov 24(%r10),%rcx\n mov 32(%r10),%r8\n mov 40(%r10),%r9\n"
        " xor %eax,%eax\n xor %r10d,%r10d\n xor %ebx,%ebx\n xor %ebp,%ebp\n"
        " xor %r12d,%r12d\n xor %r13d,%r13d\n xor %r14d,%r14d\n"
        " xor %r15d,%r15d\n pxor %xmm0,%xmm0\n pxor %xmm1,%xmm1\n"
        " call *%r11\n"
        " mov (%rsp),%rcx\n mov %rax,0(%rcx)\n mov %rdx,8(%rcx)\n"
        " movq %xmm0,16(%rcx)\n"
        " pop %rdx\n pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %rbp\n"
        " pop %rbx\n ret\n");

static uint64_t last_out_[3];
uint64_t call_native_(uint64_t target, uint64_t *args) {
  native_call((void *)target, args, last_out_);
  return last_out_[0];
}
uint64_t second_result_(void) { return last_out_[1]; }
uint64_t float_result_(void) { return last_out_[2]; }
/* An import is not resolved in the mapped image: a call of one faults there,
   and here. */
uint64_t import_(void) {
  *(volatile char *)8 = 0;
  return 0;
}

typedef uint64_t text_function(uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t);
struct entry {
  uint64_t addr;
  text_function *text;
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

/* Maps the image's segments and applies its relative relocations and those
   against a symbol the image itself defines, as the loader does when nothing
   else defines the symbol first. Imports stay unresolved. */
static void map_image(const char *path) {
  int fd = open(path, O_RDONLY);
  if (fd < 0) {
    perror("open");
    exit(2);
  }
  off_t size = lseek(fd, 0, SEEK_END);
  uint8_t *file = mmap(0, size, PROT_READ, MAP_PRIVATE, fd, 0);
  if (file == MAP_FAILED || size < (off_t)sizeof(Elf64_Ehdr)) {
    fprintf(stderr, "cannot read the image\n");
    exit(2);
  }
  Elf64_Ehdr *eh = (Elf64_Ehdr *)file;
  Elf64_Phdr *ph = (Elf64_Phdr *)(file + eh->e_phoff);
  uint64_t top = 0;
  for (int i = 0; i < eh->e_phnum; i++)
    if (ph[i].p_type == PT_LOAD && ph[i].p_vaddr + ph[i].p_memsz > top)
      top = ph[i].p_vaddr + ph[i].p_memsz;
  top = (top + 0xfff) & ~0xfffULL;
  uint8_t *base = mmap(0, top, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (base == MAP_FAILED) {
    perror("mmap image");
    exit(2);
  }
  Elf64_Dyn *dyn = 0;
  for (int i = 0; i < eh->e_phnum; i++) {
    if (ph[i].p_type == PT_LOAD)
      memcpy(base + ph[i].p_vaddr, file + ph[i].p_offset, ph[i].p_filesz);
    if (ph[i].p_type == PT_DYNAMIC)
      dyn = (Elf64_Dyn *)(base + ph[i].p_vaddr);
  }
  uint64_t rela = 0, relasz = 0, relr = 0, relrsz = 0, jmprel = 0,
           pltrelsz = 0, symtab = 0;
  for (; dyn && dyn->d_tag != DT_NULL; dyn++) {
    if (dyn->d_tag == DT_RELA) rela = dyn->d_un.d_ptr;
    if (dyn->d_tag == DT_RELASZ) relasz = dyn->d_un.d_val;
    if (dyn->d_tag == DT_JMPREL) jmprel = dyn->d_un.d_ptr;
    if (dyn->d_tag == DT_PLTRELSZ) pltrelsz = dyn->d_un.d_val;
    if (dyn->d_tag == DT_SYMTAB) symtab = dyn->d_un.d_ptr;
    if (dyn->d_tag == 36 /* DT_RELR */) relr = dyn->d_un.d_ptr;
    if (dyn->d_tag == 35 /* DT_RELRSZ */) relrsz = dyn->d_un.d_val;
  }
  for (int pass = 0; pass < 2; pass++) {
    uint64_t at = pass ? jmprel : rela, bytes = pass ? pltrelsz : relasz;
    for (uint64_t i = 0; i < bytes / sizeof(Elf64_Rela); i++) {
      Elf64_Rela *r = (Elf64_Rela *)(base + at) + i;
      unsigned type = ELF64_R_TYPE(r->r_info);
      uint64_t *slot = (uint64_t *)(base + r->r_offset);
      if (type == R_X86_64_RELATIVE)
        *slot = (uint64_t)base + r->r_addend;
      if ((type == R_X86_64_JUMP_SLOT || type == R_X86_64_GLOB_DAT ||
           type == R_X86_64_64) && symtab) {
        Elf64_Sym *sym = (Elf64_Sym *)(base + symtab) + ELF64_R_SYM(r->r_info);
        unsigned kind = ELF64_ST_TYPE(sym->st_info);
        if (sym->st_shndx != SHN_UNDEF && kind != STT_GNU_IFUNC &&
            kind != STT_TLS)
          *slot = (uint64_t)base + sym->st_value +
                  (type == R_X86_64_64 ? r->r_addend : 0);
      }
    }
  }
  uint64_t *where = 0;
  for (uint64_t i = 0; i < relrsz / 8; i++) {
    uint64_t e = ((uint64_t *)(base + relr))[i];
    if (!(e & 1)) {
      where = (uint64_t *)(base + e);
      *where++ += (uint64_t)base;
    } else {
      for (int b = 0; (e >>= 1) != 0; b++)
        if (e & 1) where[b] += (uint64_t)base;
      where += 63;
    }
  }
  BASE_ = (uint64_t)base;
}

struct record {
  uint32_t status, has_result;
  uint64_t result, other, hash;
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
  for (int i = 0; i < 6; i++) {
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
   mask signals, to set the interval timer and to exit. */
static void confine(void) {
  struct rlimit none = {0, 0};
  setrlimit(RLIMIT_CORE, &none);
  struct sock_filter filter[] = {
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_write, 0, 3),
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
               offsetof(struct seccomp_data, args[0])),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, RESULT_FD, 6, 0),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_rt_sigreturn, 4, 0),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_rt_sigprocmask, 3, 0),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_setitimer, 2, 0),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_exit_group, 1, 0),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
  };
  struct sock_fprog program = {sizeof filter / sizeof *filter, filter};
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
      prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program))
    _exit(4);
}

static void run_side(unsigned fn, int native, unsigned trials) {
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
  for (unsigned t = 0; t < trials; t++) {
    uint64_t args[16];
    make_state(fn, t, args);
    memcpy(arena_, pristine_, ARENA_SIZE);
    struct record rec = {0, 0, 0, 0, 0};
    static uint64_t out[3];
    has_result_ = 0;
    why_ = 0;
    struct itimerval tv = {{0, 0}, {0, 30000}}, off = {{0, 0}, {0, 0}};
    if (sigsetjmp(env_, 1) == 0) {
      setitimer(ITIMER_REAL, &tv, 0);
      if (native) {
        native_call((void *)(BASE_ + table_[fn].addr), args, out);
        rec.result = out[0];
        rec.other = out[2];
      } else {
        rec.result = table_[fn].text(args[0], args[1], args[2], args[3],
                                     args[4], args[5]);
      }
      setitimer(ITIMER_REAL, &off, 0);
      rec.has_result = native ? 1 : has_result_;
    } else {
      setitimer(ITIMER_REAL, &off, 0);
      rec.status = why_;
    }
    rec.hash = hash_arena();
    if (write(RESULT_FD, &rec, sizeof rec) != sizeof rec) _exit(3);
  }
  _exit(0);
}

int main(int argc, char **argv) {
  unsigned trials = argc > 2 ? atoi(argv[2]) : 16;
  if (trials > 256) trials = 256;
  map_image(argv[1]);
  arena_ = mmap(0, ARENA_SIZE, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  pristine_ = mmap(0, ARENA_SIZE, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  unsigned bad = 0, compared = 0, completed = 0, stack_only = 0, alive = 0;
  for (unsigned fn = 0; fn < count_; fn++) {
    static struct record recs[2][256];
    unsigned got[2] = {0, 0};
    int unconfined = 0;
    for (int side = 0; side < 2; side++) {
      int p[2];
      if (pipe(p)) return 2;
      fflush(stdout);
      pid_t pid = fork();
      if (pid == 0) {
        /* Only the result pipe stays open. */
        if (dup2(p[1], RESULT_FD) != RESULT_FD) _exit(4);
        if (syscall(__NR_close_range, 0, RESULT_FD - 1, 0) ||
            syscall(__NR_close_range, RESULT_FD + 1, ~0U, 0))
          for (int fd = 0; fd < 4096; fd++)
            if (fd != RESULT_FD) close(fd);
        run_side(fn, side == 0, trials);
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
      if (WIFEXITED(status) && WEXITSTATUS(status) == 4) unconfined = 1;
    }
    if (unconfined) {
      printf("REFUSED the filter that confines the image's code could not "
             "be installed\n");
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
      compared++;
      if (a->status == 2 || b->status == 2) continue; /* out of time */
      const char *what = 0;
      if (a->status != b->status)
        what = a->status ? "the machine code faults, the text does not"
                         : "the text faults, the machine code does not";
      else if (a->status == 0 && a->hash != b->hash)
        what = "memory differs";
      else if (a->status == 0 && b->has_result && a->result != b->result &&
               a->other != b->result) {
        /* A stack address left in the result register differs with the
           frames below it. */
        if ((a->result >> 40) == (b->result >> 40) &&
            (a->result >> 40) >= 0x7f) {
          stack_only++;
          continue;
        }
        what = "the result differs";
      }
      if (a->status == 0 && b->status == 0 && !what) good++;
      if (what && !reported++) {
        uint64_t args[16];
        make_state(fn, t, args);
        printf("MISMATCH 0x%lx trial %u: %s; machine code status %u result "
               "0x%lx float 0x%lx, text status %u result 0x%lx%s; arguments",
               at, t, what, a->status, (unsigned long)a->result,
               (unsigned long)a->other, b->status, (unsigned long)b->result,
               b->has_result ? "" : " (none)");
        for (int i = 0; i < 6; i++) {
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
         "differing only in a stack address %u\n",
         count_, alive, bad, compared, completed, stack_only);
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


def compile_check(compiler, funcs, texts, work):
    """Compiles every function without generating code; errors by function."""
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
    head = PRELUDE + "\n".join(lines) + "\n"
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


def choose(funcs, texts, names, broken, only):
    """The functions the run check covers, and why the others are not."""
    # Where each argument goes is not said by a call of a function that takes
    # some on the stack or in floating registers, and nothing is known of
    # what a function the text leaves out takes.
    apart = {f.addr for f in funcs
             if f.facts["incoming"] or re.search(r"\b[xyz]mm\d", f.params)}
    left_out = set(names.values()) - {f.addr for f in funcs}
    chosen, tally = [], collections.Counter()
    for index, f in enumerate(funcs):
        calls = set(int(m, 16) for m in
                    re.findall(r"CALLN_\(0x([0-9a-f]+)ULL", texts[index]))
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


def run_check(compiler, image, funcs, texts, chosen, work, trials):
    """Builds and runs the side-by-side check; its exit status."""
    source = os.path.join(work, "run.c")
    with open(source, "w") as out:
        out.write(PRELUDE.replace("extern uint64_t BASE_;", "")
                         .replace("extern int has_result_;", ""))
        out.write(HARNESS)
        for index in chosen:
            out.write(texts[index].replace("uint64_t def_",
                                           "static uint64_t def_", 1))
        out.write("static const struct entry table_[] = {\n")
        for index in chosen:
            out.write("  {0x%x, def_%x},\n" % (funcs[index].addr,
                                               funcs[index].addr))
        out.write("};\nstatic const unsigned count_ = %d;\n" % len(chosen))
    binary = os.path.join(work, "run")
    try:
        built = subprocess.run(
            [compiler, "-D_GNU_SOURCE", "-std=gnu2x", "-O0", "-fwrapv",
             "-fno-strict-aliasing", "-fpermissive", "-w", "-o", binary,
             source], capture_output=True, text=True, check=False)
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
                        "machine code (x86-64 ELF on x86-64 Linux)")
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
    argregs = SYSV if is_elf else WIN64
    texts = [transform(f, names, imports, argregs) for f in funcs]
    print("functions in the text: %d" % len(funcs))

    with tempfile.TemporaryDirectory() as temporary:
        work = args.work or temporary
        os.makedirs(work, exist_ok=True)
        kinds, errors = compile_check(args.cc, funcs, texts, work)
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

        only = int(args.only, 16) if args.only else None
        chosen, tally = choose(funcs, texts, names, broken, only)
        print("run check: %d functions covered; not covered: %s" % (
            len(chosen),
            ", ".join("%s %d" % item for item in tally.most_common()) or
            "none"))
        if args.run and chosen:
            if not is_elf or os.uname().machine != "x86_64" or \
                    not sys.platform.startswith("linux"):
                print("run check: needs an x86-64 ELF image on x86-64 Linux")
                return 2
            status = max(status, run_check(args.cc, args.image, funcs, texts,
                                           chosen, work,
                                           max(1, min(args.trials, 256))))
    return status


if __name__ == "__main__":
    sys.exit(main())
