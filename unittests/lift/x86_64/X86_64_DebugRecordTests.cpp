//===- X86_64_DebugRecordTests.cpp - Debug records C cannot spell ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// DWARF can describe a record C has no layout for, such as one with bit
/// fields. Pointers retain the debug name; by-value parameters and results
/// retain their machine carriers until a complete C layout is available.
///
//===----------------------------------------------------------------------===//

#include "NeverDLiftFixture.h"

#include "neverd/types/TypeParse.h"
#include "neverd/types/TypeRender.h"

#include <fstream>
#include <iterator>

class X86_64_DebugRecords : public NeverDLiftTest {};

static fs::path debugRecordsObj() {
  return fs::path(TEST_OBJ_DIR) / "test_debug_records.o";
}

TEST_F(X86_64_DebugRecords, RecordsCCannotSpellKeepMachineTypes) {
  ASSERT_TRUE(fs::exists(debugRecordsObj())) << debugRecordsObj();
  const auto CFile = tmpFile("debug_records.c");
  const auto R = exec(
      ndBin(), {"decompile", "-o", CFile.string(), debugRecordsObj().string()});
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::ifstream Ifs(CFile);
  ASSERT_TRUE(Ifs.good()) << CFile;
  const std::string Source((std::istreambuf_iterator<char>(Ifs)),
                           std::istreambuf_iterator<char>());
  // The record argument arrives in two registers; each is named for the
  // member it holds, with that member's type, or else for the offset of
  // its bytes.
  for (const char *Definition :
       {"flags_sum(Flags* f)", "flags_mode(Flags* f_next, int64_t f_8)",
        "flags_walk("})
    EXPECT_NE(Source.find(Definition), std::string::npos) << Source;
  // The returned record keeps the recovered result type, and says why.
  EXPECT_NE(Source.find("return=Flags"), std::string::npos) << Source;
  EXPECT_NE(Source.find("__int128 flags_make(int32_t value, uint32_t kind)"),
            std::string::npos)
      << Source;
  EXPECT_EQ(Source.find("__fastcall"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("Flags* result"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("nd_record"), std::string::npos) << Source;

  for (const char *Function : {"flags_walk", "flags_make", "flags_mode"}) {
    SCOPED_TRACE(Function);
    const auto One = exec(
        ndBin(), {"decompile", "--func", Function, debugRecordsObj().string()});
    EXPECT_EQ(One.exitCode, 0) << One.err;
    EXPECT_NE(One.out.find(Function), std::string::npos) << One.out;
  }

#if defined(__x86_64__) && !defined(_WIN32)
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "no C compiler to check the recovered return carriers";
  // The high return register contains value and both bit fields. Losing it
  // produces compilable C but changes every result of this source oracle.
  std::ofstream(CFile, std::ios::app)
      << "\nint main(void) { for (int x = -17; x != 20; ++x) "
         "if (flags_walk(x) != 6 * x + 15) return 1; return 0; }\n";
  for (const char *Optimization : {"-O0", "-O2"}) {
    const auto Executable = tmpFile("debug_records_oracle");
    const auto Built = exec(NEVERD_TEST_CLANG,
                            {"-std=c11", Optimization, "-fno-strict-aliasing",
                             CFile.string(), "-o", Executable.string()});
    ASSERT_TRUE(Built.ok()) << Built.err << Source;
    const auto Run = exec(Executable.string(), {});
    EXPECT_TRUE(Run.ok()) << "exit " << Run.exitCode << Source;
  }
#endif
}

// A wrapper passes its `sigset_t *` on to sigsuspend's `const sigset_t *`,
// through the PLT a dynamically linked program calls it by, and main a
// local's address to sigemptyset, which <signal.h> declares.  C converts a
// pointer to the parameter's own record itself; glibc's sigset_t is a
// typedef of an untagged record, so a cast naming `struct __sigset_t` names
// a type no declaration has.  Both writers' C compiles: LLVM C declared
// sigsuspend again, from its types, beside <signal.h>'s declaration.
TEST_F(X86_64_DebugRecords, APointerToTheParametersOwnRecordPassesAsItIs) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "needs a dynamically linked x86-64 Linux program";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "no C compiler to build the program";
  const auto Program = tmpFile("sigset_wrapper.c");
  std::ofstream(Program) << R"c(
#include <signal.h>
#include <stddef.h>
__attribute__((noinline)) int wait_for(sigset_t *s) { return sigsuspend(s); }
int main(int c, char **v) {
  (void)v;
  sigset_t s;
  sigemptyset(&s);
  return c > 5 ? wait_for(&s) : 0;
}
)c";
  const auto Executable = tmpFile("sigset_wrapper");
  const auto Built = exec(NEVERD_TEST_CLANG, {"-O1", "-g", Program.string(),
                                              "-o", Executable.string()});
  ASSERT_TRUE(Built.ok()) << Built.err;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const auto CFile =
        tmpFile(LLVM ? "sigset_wrapper_llvm.c" : "sigset_wrapper_out.c");
    std::vector<std::string> Arguments = {"decompile"};
    if (LLVM)
      Arguments.push_back("--llvm");
    Arguments.insert(Arguments.end(),
                     {"-o", CFile.string(), Executable.string()});
    const auto R = exec(ndBin(), Arguments);
    ASSERT_EQ(R.exitCode, 0) << R.err;
    std::ifstream Ifs(CFile);
    ASSERT_TRUE(Ifs.good()) << CFile;
    const std::string Source((std::istreambuf_iterator<char>(Ifs)),
                             std::istreambuf_iterator<char>());
    EXPECT_EQ(Source.find("struct __sigset_t *)"), std::string::npos) << Source;
    // Both writers write wait_for and main: LLVM C could not spell the
    // pointer to glibc's anonymous record, and left both out.
    EXPECT_EQ(Source.find("not-decompiled: wait_for "), std::string::npos)
        << Source;
    EXPECT_EQ(Source.find("not-decompiled: main "), std::string::npos)
        << Source;
    EXPECT_NE(Source.find("sigemptyset("), std::string::npos) << Source;
    const auto Checked =
        exec(NEVERD_TEST_CLANG,
             {"-std=c11", "-fsyntax-only", "-Werror=int-conversion",
              "-Werror=incompatible-pointer-types", CFile.string()});
    EXPECT_TRUE(Checked.ok()) << Checked.err << Source;
  }
#endif
}

// A program passes its callback to clone, whose header types the parameter
// `int (*)(void *)`, while LLVM C's definition of the callback types its
// result as the machine returns it.  The callback converts to the
// parameter's type, as HighC passes it: LLVM C passed an incompatible
// function pointer.
TEST_F(X86_64_DebugRecords, ACallbackTakesTheTypeItsHeaderParameterHas) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "needs a dynamically linked x86-64 Linux program";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "no C compiler to build the program";
  const auto Program = tmpFile("clone_callback.c");
  std::ofstream(Program) << R"c(
#define _GNU_SOURCE
#include <sched.h>
#include <signal.h>
static int child(void *arg) { return *(int *)arg; }
int main(int c, char **v) {
  (void)v;
  static char stack[65536];
  int x = c;
  return clone(child, stack + sizeof stack, SIGCHLD, &x);
}
)c";
  const auto Executable = tmpFile("clone_callback");
  const auto Built = exec(NEVERD_TEST_CLANG, {"-O1", "-g", Program.string(),
                                              "-o", Executable.string()});
  ASSERT_TRUE(Built.ok()) << Built.err;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const auto CFile =
        tmpFile(LLVM ? "clone_callback_llvm.c" : "clone_callback_high.c");
    std::vector<std::string> Arguments = {"decompile"};
    if (LLVM)
      Arguments.push_back("--llvm");
    Arguments.insert(Arguments.end(),
                     {"-o", CFile.string(), Executable.string()});
    const auto R = exec(ndBin(), Arguments);
    ASSERT_EQ(R.exitCode, 0) << R.err;
    std::ifstream Ifs(CFile);
    ASSERT_TRUE(Ifs.good()) << CFile;
    const std::string Source((std::istreambuf_iterator<char>(Ifs)),
                             std::istreambuf_iterator<char>());
    ASSERT_NE(Source.find("clone("), std::string::npos) << Source;
    const auto Checked =
        exec(NEVERD_TEST_CLANG,
             {"-std=c11", "-fsyntax-only", "-Werror=int-conversion",
              "-Werror=incompatible-pointer-types",
              "-Werror=incompatible-function-pointer-types", CFile.string()});
    EXPECT_TRUE(Checked.ok()) << Checked.err << Source;
  }
#endif
}

// A position-dependent program that takes qsort's address makes its PLT
// entry the routine's canonical address.  LLVM C defines that entry by the
// routine's name, and the entry calls the import, which the unit then
// names otherwise and declares from its types.  The entry's comparator
// converts to the parameter as that declaration spells it; qsort's own
// declaration's `const void *` made an incompatible function pointer.
// HighC leaves the entry out of a whole program's unit and calls qsort.
TEST_F(X86_64_DebugRecords, ARenamedImportTakesArgumentsAsItsDeclarationSays) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "needs a dynamically linked x86-64 Linux program";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "no C compiler to build the program";
  const auto Program = tmpFile("canonical_plt.c");
  std::ofstream(Program) << R"c(
#include <stdlib.h>
static int by_value(const void *a, const void *b) {
  return *(const int *)a - *(const int *)b;
}
void (*volatile keep)(void *, size_t, size_t,
                      int (*)(const void *, const void *));
int main(int c, char **v) {
  (void)v;
  int a[4] = {c, 3, 1, 2};
  keep = qsort;
  keep(a, 4, sizeof a[0], by_value);
  return a[0];
}
)c";
  const auto Executable = tmpFile("canonical_plt");
  const auto Built =
      exec(NEVERD_TEST_CLANG, {"-O1", "-g", "-fno-pic", "-no-pie",
                               Program.string(), "-o", Executable.string()});
  ASSERT_TRUE(Built.ok()) << Built.err;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const auto CFile =
        tmpFile(LLVM ? "canonical_plt_llvm.c" : "canonical_plt_high.c");
    std::vector<std::string> Arguments = {"decompile"};
    if (LLVM)
      Arguments.push_back("--llvm");
    Arguments.insert(Arguments.end(),
                     {"-o", CFile.string(), Executable.string()});
    const auto R = exec(ndBin(), Arguments);
    ASSERT_EQ(R.exitCode, 0) << R.err;
    std::ifstream Ifs(CFile);
    ASSERT_TRUE(Ifs.good()) << CFile;
    const std::string Source((std::istreambuf_iterator<char>(Ifs)),
                             std::istreambuf_iterator<char>());
    // A whole program's HighC unit leaves the entry out, as the linker's
    // stub for the import it is: its call names qsort, which <stdlib.h>
    // declares, and nothing defines the entry under another name.
    if (!LLVM) {
      EXPECT_EQ(Source.find("extern void qsort_"), std::string::npos) << Source;
      EXPECT_NE(Source.find("qsort("), std::string::npos) << Source;
    }
    const auto Checked =
        exec(NEVERD_TEST_CLANG,
             {"-std=c11", "-fsyntax-only", "-Werror=int-conversion",
              "-Werror=incompatible-pointer-types",
              "-Werror=incompatible-function-pointer-types", CFile.string()});
    EXPECT_TRUE(Checked.ok()) << Checked.err << Source;
  }
#endif
}

// A program calls the ten POSIX signal routines the C library's registry
// lacked.  A unit takes each from <signal.h>, and converts its arguments
// by what the header's parameters are; declared from their types beside
// the header, they conflicted with it, and LLVM C assigned psignal's void.
TEST_F(X86_64_DebugRecords, SignalRoutinesComeFromTheirHeader) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "needs a dynamically linked x86-64 Linux program";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "no C compiler to build the program";
  const auto Program = tmpFile("signal_routines.c");
  std::ofstream(Program) << R"c(
#define _GNU_SOURCE
#include <signal.h>
#include <time.h>
#include <unistd.h>
__attribute__((noinline)) int use(int c, char **v) {
  sigset_t s, p;
  siginfo_t info;
  struct timespec t = {0, 1};
  union sigval val;
  int sig = 0, r = 0;
  sigemptyset(&s);
  sigaddset(&s, SIGUSR1);
  val.sival_int = c;
  r += sigpending(&p);
  if (c > 100) r += sigsuspend(&s);
  if (c > 101) r += sigwait(&s, &sig);
  if (c > 102) r += sigwaitinfo(&s, &info);
  if (c > 103) r += sigtimedwait(&s, &info, &t);
  if (c > 104) r += sigqueue(getpid(), SIGUSR1, val);
  if (c > 105) r += killpg(getpgrp(), 0);
  if (c > 106) psignal(SIGUSR1, v[0]);
  if (c > 107) psiginfo(&info, v[0]);
  if (c > 108) r += siginterrupt(SIGUSR1, 1);
  return r + sig;
}
int main(int c, char **v) { return use(c, v); }
)c";
  const auto Executable = tmpFile("signal_routines");
  const auto Built =
      exec(NEVERD_TEST_CLANG, {"-O1", "-g", "-Wno-deprecated-declarations",
                               Program.string(), "-o", Executable.string()});
  ASSERT_TRUE(Built.ok()) << Built.err;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const auto CFile =
        tmpFile(LLVM ? "signal_routines_llvm.c" : "signal_routines_high.c");
    std::vector<std::string> Arguments = {"decompile"};
    if (LLVM)
      Arguments.push_back("--llvm");
    Arguments.insert(Arguments.end(),
                     {"-o", CFile.string(), Executable.string()});
    const auto R = exec(ndBin(), Arguments);
    ASSERT_EQ(R.exitCode, 0) << R.err;
    std::ifstream Ifs(CFile);
    ASSERT_TRUE(Ifs.good()) << CFile;
    const std::string Source((std::istreambuf_iterator<char>(Ifs)),
                             std::istreambuf_iterator<char>());
    for (const char *Routine :
         {"sigsuspend(", "sigpending(", "sigwait(", "sigwaitinfo(",
          "sigtimedwait(", "sigqueue(", "killpg(", "psignal(", "psiginfo(",
          "siginterrupt("})
      EXPECT_NE(Source.find(Routine), std::string::npos) << Routine;
    const auto Checked =
        exec(NEVERD_TEST_CLANG,
             {"-std=c11", "-fsyntax-only", "-Werror=int-conversion",
              "-Werror=incompatible-pointer-types",
              "-Werror=incompatible-function-pointer-types", CFile.string()});
    EXPECT_TRUE(Checked.ok()) << Checked.err << Source;
  }
#endif
}

TEST_F(X86_64_DebugRecords, StdioRecordChecksArrayBoundsAcrossGlibcVersions) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "needs the Linux x86-64 data model";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "needs a C compiler";
  // A program's DWARF may describe a different glibc release from the
  // bundled library. Both array bounds below leave sizeof and offsetof
  // unchanged. The compiler's header has to agree on the member type too.
  neverd::types::TypeLibrary Library(neverd::types::DataModel::LP64);
  ASSERT_TRUE(neverd::types::parseCTypes(
                  "struct _IO_FILE { char *buffer; char slot[1]; };", Library)
                  .ok());
  neverd::types::RenderOptions Options;
  Options.Asserts = true;
  const auto Rendered = neverd::types::renderEmbeddedC(
      Library, {Library.find("_IO_FILE")}, Options);
  const auto Source = tmpFile("stream.c");
  std::ofstream(Source) << "#include <stdio.h>\n"
                        << Rendered.Text << "\nstruct _IO_FILE object;\n";
  const auto Header = tmpFile("stdio.h");
  for (const int Bound : {0, 1, 2}) {
    SCOPED_TRACE(Bound);
    std::ofstream Out(Header);
    if (Bound)
      Out << "#pragma once\n#define __GLIBC__ 2\n"
             "#define __struct_FILE_defined 1\n"
          << "struct _IO_FILE { char *buffer; char slot[" << Bound << "]; };\n";
    Out.close();
    ASSERT_TRUE(Out);
    const auto Checked = exec(NEVERD_TEST_CLANG,
                              {"-std=c11", "-fsyntax-only", "-I",
                               Header.parent_path().string(), Source.string()});
    if (Bound == 2) {
      EXPECT_FALSE(Checked.ok());
      EXPECT_NE(Checked.err.find("_IO_FILE.slot type"), std::string::npos)
          << Checked.err;
    } else {
      EXPECT_TRUE(Checked.ok()) << Checked.err;
    }
  }
#endif
}

// slot_set stores a pointer parameter whole into an integer member, which C
// converts only by a cast; slot_move moves a 16-byte array member as one
// value, which C neither reads nor assigns as one.  Both writers' C must be
// C: each wrote one of them as a plain assignment.
// struct sigaction beside sigaction() is spelled by its tag wherever it is a
// type; LLVM C spells it so in the text it wrote, and turned the string
// "sigaction failed" its comment quotes into "struct sigaction failed".
TEST_F(X86_64_DebugRecords, ATagSpellingLeavesStringsAsTheyAre) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "needs a dynamically linked x86-64 Linux program";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "no C compiler to build the program";
  const auto Program = tmpFile("sigaction_string.c");
  std::ofstream(Program) << R"c(
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
__attribute__((noinline)) void fail(const char *m, int n) {
  fwrite(m, 1, n, stderr);
  abort();
}
__attribute__((noinline)) int install(int sig, const struct sigaction *sa) {
  if (sigaction(sig, sa, 0) != 0)
    fail("sigaction failed", 16);
  return 0;
}
static void handler(int s) { (void)s; }
int main(void) {
  struct sigaction sa = {0};
  sa.sa_handler = handler;
  return install(SIGINT, &sa);
}
)c";
  const auto Executable = tmpFile("sigaction_string");
  const auto Built = exec(NEVERD_TEST_CLANG, {"-O1", "-g", Program.string(),
                                              "-o", Executable.string()});
  ASSERT_TRUE(Built.ok()) << Built.err;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const auto CFile =
        tmpFile(LLVM ? "sigaction_string_llvm.c" : "sigaction_string_high.c");
    std::vector<std::string> Arguments = {"decompile"};
    if (LLVM)
      Arguments.push_back("--llvm");
    Arguments.insert(Arguments.end(),
                     {"-o", CFile.string(), Executable.string()});
    const auto R = exec(ndBin(), Arguments);
    ASSERT_EQ(R.exitCode, 0) << R.err;
    std::ifstream Ifs(CFile);
    ASSERT_TRUE(Ifs.good()) << CFile;
    const std::string Source((std::istreambuf_iterator<char>(Ifs)),
                             std::istreambuf_iterator<char>());
    EXPECT_NE(Source.find("\"sigaction failed\""), std::string::npos) << Source;
    EXPECT_EQ(Source.find("struct sigaction failed"), std::string::npos)
        << Source;
    // The parameter is the record, spelled by its tag.
    EXPECT_NE(Source.find("struct sigaction* sa"), std::string::npos) << Source;
    const auto Checked =
        exec(NEVERD_TEST_CLANG,
             {"-std=c11", "-fsyntax-only", "-Werror=int-conversion",
              "-Werror=incompatible-pointer-types", CFile.string()});
    EXPECT_TRUE(Checked.ok()) << Checked.err << Source;
  }
#endif
}

TEST_F(X86_64_DebugRecords, MembersTakeOnlyWhatCAssignsThem) {
  ASSERT_TRUE(fs::exists(debugRecordsObj())) << debugRecordsObj();
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const auto CFile =
        tmpFile(LLVM ? "debug_records_llvm.c" : "debug_records_high.c");
    std::vector<std::string> Arguments = {"decompile"};
    if (LLVM)
      Arguments.push_back("--llvm");
    Arguments.insert(Arguments.end(),
                     {"-o", CFile.string(), debugRecordsObj().string()});
    const auto R = exec(ndBin(), Arguments);
    ASSERT_EQ(R.exitCode, 0) << R.err;
    std::ifstream Ifs(CFile);
    ASSERT_TRUE(Ifs.good()) << CFile;
    const std::string Source((std::istreambuf_iterator<char>(Ifs)),
                             std::istreambuf_iterator<char>());
    ASSERT_NE(Source.find("slot_set("), std::string::npos) << Source;
    ASSERT_NE(Source.find("slot_move("), std::string::npos) << Source;
    EXPECT_EQ(Source.find("= s->tag;"), std::string::npos) << Source;
    EXPECT_EQ(Source.find("s->addr = p;"), std::string::npos) << Source;
#if defined(__x86_64__) && !defined(_WIN32)
    if (!hasCrossTargetClang())
      continue;
    const auto Checked =
        exec(NEVERD_TEST_CLANG,
             {"-std=c11", "-fsyntax-only", "-Werror=int-conversion",
              "-Werror=incompatible-pointer-types", CFile.string()});
    EXPECT_TRUE(Checked.ok()) << Checked.err << Source;
#endif
  }
}

// The parts of a C++ parameter pack share its name, which C gives to one
// parameter only.  Clang repeats the name; GCC lists the parts without one,
// below an entry for the pack.
TEST_F(X86_64_DebugRecords, EveryPartOfAPackHasAName) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the ELF fixture requires cross-target clang";
  const auto Repeated = tmpFile("repeated.cpp"), Listed = tmpFile("listed.s");
  std::ofstream(Repeated) << R"(
namespace {
template <class... Args>
__attribute__((noinline)) int gather(int head, Args... rest) {
  return head + (0 - ... - (int)rest);
}
}
extern "C" int gathered(int head, int A, int B) { return gather(head, A, B); }
)";
  std::ofstream(Listed) << R"(
	.text
	.globl	gathered
	.type	gathered,@function
gathered:
.Lbegin:
	leal	(%rdi,%rsi), %eax
	subl	%edx, %eax
	retq
.Lend:
	.size	gathered, .-gathered
	.section	.debug_abbrev,"",@progbits
.Labbrev:
	.uleb128 1; .uleb128 0x11; .byte 1        # compile unit
	.uleb128 0x03; .uleb128 0x08              # name
	.uleb128 0x13; .uleb128 0x0b              # language
	.uleb128 0x11; .uleb128 0x01              # low_pc
	.uleb128 0x12; .uleb128 0x07              # high_pc
	.byte 0, 0
	.uleb128 2; .uleb128 0x2e; .byte 1        # subprogram
	.uleb128 0x3f; .uleb128 0x19              # external
	.uleb128 0x03; .uleb128 0x08              # name
	.uleb128 0x49; .uleb128 0x13              # type
	.uleb128 0x11; .uleb128 0x01              # low_pc
	.uleb128 0x12; .uleb128 0x07              # high_pc
	.byte 0, 0
	.uleb128 3; .uleb128 0x05; .byte 0        # parameter
	.uleb128 0x03; .uleb128 0x08              # name
	.uleb128 0x49; .uleb128 0x13              # type
	.byte 0, 0
	.uleb128 4; .uleb128 0x4108; .byte 1      # parameter pack
	.uleb128 0x03; .uleb128 0x08              # name
	.byte 0, 0
	.uleb128 5; .uleb128 0x05; .byte 0        # one of a pack
	.uleb128 0x49; .uleb128 0x13              # type
	.byte 0, 0
	.uleb128 6; .uleb128 0x24; .byte 0        # base type
	.uleb128 0x03; .uleb128 0x08              # name
	.uleb128 0x3e; .uleb128 0x0b              # encoding
	.uleb128 0x0b; .uleb128 0x0b              # byte size
	.byte 0, 0
	.byte 0
	.section	.debug_info,"",@progbits
.Lunit:
	.long	.Lunit_end-.Lversion
.Lversion:
	.short	4
	.long	.Labbrev
	.byte	8
	.uleb128 1; .asciz "pack.cpp"; .byte 0x21; .quad .Lbegin; .quad .Lend-.Lbegin
	.uleb128 2; .asciz "gathered"; .long .Lint-.Lunit; .quad .Lbegin; .quad .Lend-.Lbegin
	.uleb128 3; .asciz "head"; .long .Lint-.Lunit
	.uleb128 4; .asciz "rest"
	.uleb128 5; .long .Lint-.Lunit
	.uleb128 5; .long .Lint-.Lunit
	.byte 0, 0
.Lint:
	.uleb128 6; .asciz "int"; .byte 5, 4
	.byte 0
.Lunit_end:
)";
  const auto Heading = [&](const fs::path &Input, const std::string &Function,
                           const std::string &Route) {
    const auto Object = tmpFile("pack.o"), CFile = tmpFile("pack.c");
    const auto Built =
        exec(NEVERD_TEST_CLANG, {"--target=x86_64-linux-gnu", "-O1", "-g", "-c",
                                 Input.string(), "-o", Object.string()});
    EXPECT_TRUE(Built.ok()) << Built.err;
    std::vector<std::string> Arguments = {"decompile", "--func", Function, "-o",
                                          CFile.string()};
    if (!Route.empty())
      Arguments.push_back(Route);
    Arguments.push_back(Object.string());
    const auto R = exec(ndBin(), Arguments);
    EXPECT_EQ(R.exitCode, 0) << R.err;
    std::ifstream Ifs(CFile);
    std::string Found;
    for (std::string Line; std::getline(Ifs, Line);)
      if (Line.find(") {") != std::string::npos && Line[0] != ' ')
        Found = Line;
    return Found;
  };
  for (const std::string Route : {"", "--llvm"}) {
    SCOPED_TRACE(Route);
    for (const std::string &Text :
         {Heading(Listed, "gathered", Route),
          Heading(Repeated, "_ZN12_GLOBAL__N_16gatherIJiiEEEiiDpT_", Route)})
      for (const char *Name : {" head,", " rest_0,", " rest_1)"})
        EXPECT_NE(Text.find(Name), std::string::npos) << Name << ": " << Text;
  }
}
