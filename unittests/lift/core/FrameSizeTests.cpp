//===- FrameSizeTests.cpp - Stack that recompiled C takes ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The C both views print allocates the objects of the original's frame, not
/// the rest of it: a compiler saves registers and passes arguments anew.
///
//===----------------------------------------------------------------------===//

#include "NeverDLiftFixture.h"
#include "gtest/gtest.h"

#include <cstdint>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

/// Functions that hand addresses of their frame to others, each beside what a
/// machine frame holds and C's does not.
constexpr char kSource[] = R"(
typedef unsigned long long u64;
typedef unsigned char u8;
#define SHOWN __declspec(dllexport) __declspec(noinline)
volatile int One = 1;

SHOWN void fill(int *p, int n) { for (int i = 0; i < n; ++i) p[i] = 7 * i + One; }
SHOWN void bump(int *p) { *p += One; }
SHOWN int seven(int a, int b, int c, int d, int e, int *f, int *g) {
  *f += e; *g += *f + d;
  return a + b * 2 + c * 3 + d * 4 + e * 5;
}
SHOWN int six(int a, int b, int c, int d, int e, int *f) {
  *f += e;
  return a + b * 2 + c * 3 + d * 4 + e * 5;
}
struct node { struct node *next, *prev; };
struct rec { int before; int tag; struct node link; int after; };
SHOWN int container(struct node *n) {
  struct rec *r = (struct rec *)((char *)n - (u64)&((struct rec *)0)->link);
  int v = r->before * 100 + r->tag * 10 + r->after;
  r->after = 9;
  return v;
}

/* An object only the callee fills. */
SHOWN int buffer(int n) { int t[5]; fill(t, n); return t[0] + t[4]; }
/* A record whose callee goes back to its start. */
SHOWN int record(int a) {
  struct rec r;
  r.before = a; r.tag = 2; r.after = 3;
  r.link.next = r.link.prev = &r.link;
  return container(&r.link) * 10 + r.after;
}
/* Seven arguments, three of them on the stack. */
SHOWN int passes(int a) {
  int x = a, y = a + 1;
  int r = seven(a, 2, 3, 4, 5 + One, &x, &y);
  r = r * 10 + seven(r, x, y, a, 6, &y, &x);
  return r + x * 3 + y;
}
/* Registers kept across the calls of a loop. */
SHOWN int keeps(int a, int b, int c) {
  int s = 0;
  for (int i = 0; i < a; ++i) {
    int t = i * b + c;
    bump(&t);
    s = s * 3 + t + six(i, b, 5, 7, s, &t);
  }
  return s;
}
/* Two arrays, with a pointer that walks each. */
SHOWN int walks(int n) {
  int t[6], u[5];
  fill(t, 6); fill(u, 5);
  int s = 0;
  for (int *p = t; p != t + 6; ++p) s = s * 3 + *p;
  for (int *q = u + 4; q >= u; --q) s = s * 2 + *q;
  return s + n;
}
/* Arrays that a run-time value indexes. */
SHOWN int indexed(int n) {
  int left[6], right[5];
  fill(left, 6); fill(right, 5);
  return left[n] * 100 + right[n];
}
)";

/// Two functions that pass five words and hand on the address of the second
/// field of an object behind them. One saves a register where Microsoft's
/// compiler does, which rounds the words up to the stack's alignment. The other
/// is anyone's, whose object may begin right behind them.
constexpr char kAssembly[] = R"(
        .text
        .globl  set, get, five, rounded, anyones
        .p2align 4
set:    movslq  One(%rip), %rax
        addq    $30, %rax
        movq    %rax, -8(%rcx)
        retq
        .p2align 4
get:    movq    -8(%rcx), %rax
        addq    (%rcx), %rax
        .ifdef observe_address
        andl    $15, %ecx
        addq    %rcx, %rax
        .endif
        retq
        .p2align 4
five:   movl    40(%rsp), %eax
        addl    %ecx, %eax
        leal    (%rax,%rdx,2), %eax
        leal    (%rax,%r8,2), %eax
        addl    %r9d, %eax
        retq

        .p2align 4
        .seh_proc rounded
rounded:
        pushq   %rdi
        .seh_pushreg %rdi
        subq    $64, %rsp
        .seh_stackalloc 64
        movq    %rbx, 80(%rsp)
        .seh_savereg %rbx, 80
        .seh_endprologue
        movslq  %ecx, %rbx
        leaq    56(%rsp), %rcx
        movq    %rbx, 56(%rsp)
        callq   set
        movl    $4, 32(%rsp)
        movl    %ebx, %ecx
        movl    $1, %edx
        movl    $2, %r8d
        movl    $3, %r9d
        callq   five
        movl    %eax, %edi
        leaq    56(%rsp), %rcx
        callq   get
        addl    %edi, %eax
        movq    80(%rsp), %rbx
        addq    $64, %rsp
        popq    %rdi
        retq
        .seh_endproc

        .p2align 4
        .seh_proc anyones
anyones:
        pushq   %rdi
        .seh_pushreg %rdi
        subq    $64, %rsp
        .seh_stackalloc 64
        .seh_endprologue
        movslq  %ecx, %rdi
        leaq    56(%rsp), %rcx
        movq    %rdi, 56(%rsp)
        callq   set
        movl    $4, 32(%rsp)
        movl    %edi, %ecx
        movl    $1, %edx
        movl    $2, %r8d
        movl    $3, %r9d
        callq   five
        movl    %eax, %edi
        leaq    56(%rsp), %rcx
        callq   get
        addl    %edi, %eax
        addq    $64, %rsp
        popq    %rdi
        retq
        .seh_endproc

        .data
        .globl  One
One:    .long   1
        .section .drectve,"yn"
        .ascii  " /export:rounded /export:anyones"
)";

class FrameSize : public NeverDLiftTest {
protected:
  static std::string textOf(const fs::path &File) {
    std::ifstream Input(File);
    return {std::istreambuf_iterator<char>(Input), {}};
  }
  /// The bytes of stack each function takes that \p File, C or an object's
  /// source, compiles to.
  std::map<std::string, unsigned> stackOf(const fs::path &File,
                                          const std::string &Level) {
    const fs::path Object = File.string() + Level + ".obj";
    const auto Compiled =
        exec(NEVERD_TEST_CLANG,
             {"--target=x86_64-pc-windows-msvc", "-ffreestanding", Level, "-w",
              "-fno-inline", "-fno-strict-aliasing", "-fstack-usage", "-c",
              File.string(), "-o", Object.string()});
    EXPECT_TRUE(Compiled.ok()) << Compiled.err << textOf(File);
    // Each line is the function's place, its bytes and how they vary.
    std::map<std::string, unsigned> Sizes;
    fs::path Usage = Object;
    std::istringstream Lines(textOf(Usage.replace_extension(".su")));
    for (std::string Line; std::getline(Lines, Line);) {
      const size_t Tab = Line.find('\t');
      const size_t Name = Line.rfind(':', Tab) + 1;
      Sizes[Line.substr(Name, Tab - Name)] =
          static_cast<unsigned>(std::stoul(Line.substr(Tab + 1)));
    }
    return Sizes;
  }

  /// Links \p Object and prints it as C in one of the views.
  fs::path exportOf(const fs::path &Object, bool LLVM) {
    const fs::path DLL = Object.string() + ".dll";
    const auto Linked =
        exec("lld-link", {"/dll", "/noentry", "/nodefaultlib", "/machine:x64",
                          "/out:" + DLL.string(), Object.string()});
    EXPECT_TRUE(Linked.ok()) << Linked.err;
    const fs::path C = Object.string() + (LLVM ? ".llvm.c" : ".high.c");
    std::vector<std::string> Arguments{"decompile", "-o", C.string(),
                                       DLL.string()};
    if (LLVM)
      Arguments.insert(Arguments.begin() + 1, "--llvm");
    const auto Decompiled = exec(ndBin(), Arguments);
    EXPECT_TRUE(Decompiled.ok()) << Decompiled.err;
    return C;
  }
};

TEST_F(FrameSize, BothViewsTakeWhatTheOriginalTakes) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the x64 PE fixture requires cross-target clang";
  if (!exec("lld-link", {"--version"}).ok())
    GTEST_SKIP() << "lld-link is unavailable";
  const fs::path Source = tmpFile("frames.c");
  std::ofstream(Source) << kSource;
  for (const char *Level : {"-O1", "-O2"}) {
    SCOPED_TRACE(Level);
    const auto Original = stackOf(Source, Level);
    for (const bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
      const fs::path C = exportOf(Source.string() + Level + ".obj", LLVM);
      const auto Rebuilt = stackOf(C, Level);
      for (const char *Name :
           {"buffer", "record", "passes", "keeps", "walks", "indexed"}) {
        // The registers the compiler saves are its own choice, and with them
        // one step of the stack's alignment.
        constexpr unsigned Step = 16;
        ASSERT_TRUE(Original.contains(Name) && Rebuilt.contains(Name)) << Name;
        EXPECT_LE(Rebuilt.at(Name), Original.at(Name) + Step) << Name << '\n'
                                                              << textOf(C);
      }
    }
  }
}

TEST_F(FrameSize, WhatMicrosoftsCompilerRoundsUpIsNoObject) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the x64 PE fixture requires cross-target clang";
  if (!exec("lld-link", {"--version"}).ok())
    GTEST_SKIP() << "lld-link is unavailable";
  const fs::path Source = tmpFile("rounded.s"), Object = tmpFile("rounded.obj");
  std::ofstream(Source) << kAssembly;
  const auto Assembled =
      exec(NEVERD_TEST_CLANG, {"--target=x86_64-pc-windows-msvc", "-c",
                               Source.string(), "-o", Object.string()});
  ASSERT_TRUE(Assembled.ok()) << Assembled.err;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const std::string Text = textOf(exportOf(Object, LLVM));
    const auto BodyOf = [&](const std::string &Name) {
      const size_t Begin =
          Text.find(" " + Name + "(int32_t arg0) {") != std::string::npos
              ? Text.find(" " + Name + "(int32_t arg0) {")
              : Text.find(" " + Name + "(uint32_t arg0) {");
      return Begin == std::string::npos
                 ? std::string()
                 : Text.substr(Begin, Text.find("\n}", Begin) - Begin);
    };
    // The object's first field, which only callees touch.
    EXPECT_NE(BodyOf("rounded").find("uint8_t gap0[8];"), std::string::npos)
        << Text;
    // It and the word that may be its as well.
    EXPECT_NE(BodyOf("anyones").find("uint8_t gap0[16];"), std::string::npos)
        << Text;
  }
}

TEST_F(FrameSize, AnUnlistedLeafCanAlsoReadTheAddress) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the x64 PE fixture requires cross-target clang";
  if (!exec("lld-link", {"--version"}).ok())
    GTEST_SKIP() << "lld-link is unavailable";
  const fs::path Source = tmpFile("address.s"), Object = tmpFile("address.obj");
  std::ofstream(Source) << ".set observe_address, 1\n" << kAssembly;
  const auto Assembled =
      exec(NEVERD_TEST_CLANG, {"--target=x86_64-pc-windows-msvc", "-c",
                               Source.string(), "-o", Object.string()});
  ASSERT_TRUE(Assembled.ok()) << Assembled.err;
  // Same two callers, same frame, same arity. The unexported reader now
  // also masks the address. The second object needs a further eight bytes
  // before it to reproduce that address modulo the stack alignment.
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const std::string Text = textOf(exportOf(Object, LLVM));
    EXPECT_NE(Text.find("_Alignas(16)"), std::string::npos) << Text;
    EXPECT_NE(Text.find("uint8_t gap0[8];"), std::string::npos) << Text;
    EXPECT_NE(Text.find("uint8_t gap0[24];"), std::string::npos) << Text;
  }
}

} // namespace
