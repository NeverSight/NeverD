//===- CILRecoveryTests.cpp - C of CLI assemblies -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The C of a CLI assembly a C# compiler built (unittests/Inputs/cil),
/// compiled and run against the values the .NET runtime gives.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/pipeline/CILRecovery.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> fixture() {
  const auto Path = std::filesystem::path(__FILE__).parent_path() /
                    "../../Inputs/cil/Methods.dll";
  auto Buffer = llvm::MemoryBuffer::getFile(Path.string(), /*IsText=*/false,
                                            /*RequiresNullTerminator=*/false);
  if (!Buffer)
    return {};
  const llvm::StringRef Bytes = (*Buffer)->getBuffer();
  return std::vector<uint8_t>(Bytes.begin(), Bytes.end());
}

std::string clang() {
#ifdef NEVERD_TEST_CLANG
  return NEVERD_TEST_CLANG;
#else
  auto Program = llvm::sys::findProgramByName("clang");
  return Program ? *Program : std::string();
#endif
}

/// A C unit clang builds into a temporary program, and what it prints.
class Program {
public:
  explicit Program(std::string Compiler) : Compiler(std::move(Compiler)) {
    EXPECT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-cil", "c", Source));
    EXPECT_FALSE(
        llvm::sys::fs::createTemporaryFile("neverd-cil", "exe", Binary));
    EXPECT_FALSE(
        llvm::sys::fs::createTemporaryFile("neverd-cil", "out", Output));
  }
  ~Program() {
    llvm::sys::fs::remove(Source);
    llvm::sys::fs::remove(Binary);
    llvm::sys::fs::remove(Output);
  }

  /// Whether \p Unit builds at \p Level, every warning C's rules for a
  /// return and a declaration give an error; Error says why not.
  bool build(const std::string &Unit, llvm::StringRef Level) {
    {
      std::error_code EC;
      llvm::raw_fd_ostream Out(Source, EC);
      if (EC) {
        Error = EC.message();
        return false;
      }
      Out << Unit;
    }
    llvm::SmallVector<llvm::StringRef, 12> Arguments = {
        Compiler,
        Level,
        "-std=c11",
        "-Werror=return-type",
        "-Werror=implicit-function-declaration",
        "-fno-strict-aliasing",
        Source,
        "-o",
        Binary};
#ifndef _WIN32
    Arguments.push_back("-lm");
#endif
    return llvm::sys::ExecuteAndWait(Compiler, Arguments, std::nullopt, {}, 120,
                                     0, &Error) == 0;
  }

  /// What the program prints, or none when it does not exit with 0.
  std::optional<std::string> run() {
    const std::optional<llvm::StringRef> Redirects[] = {
        std::nullopt, llvm::StringRef(Output), std::nullopt};
    if (llvm::sys::ExecuteAndWait(Binary, {Binary}, std::nullopt, Redirects, 60,
                                  0, &Error) != 0)
      return std::nullopt;
    auto Printed = llvm::MemoryBuffer::getFile(Output);
    if (!Printed)
      return std::nullopt;
    return (*Printed)->getBuffer().str();
  }

  std::string Error;

private:
  std::string Compiler;
  llvm::SmallString<128> Source, Binary, Output;
};

/// What the runtime provides, for the C to call: the throw helpers raise
/// by a jump back to the call that is running, the allocations give
/// objects that name their types, and Console.WriteLine keeps its text.
const char *const Runtime = R"(
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
static jmp_buf Env;
static const char *Thrown;
static char Out[64];
struct object {
  const char *Type;
};
static struct object ACounter = {"Counter"};
static struct object AFailure = {"InvalidOperationException"};
_Noreturn void throw_DivideByZeroException(void) {
  Thrown = "DivideByZeroException";
  longjmp(Env, 1);
}
_Noreturn void throw_OverflowException(void) {
  Thrown = "OverflowException";
  longjmp(Env, 1);
}
_Noreturn void throw_NullReferenceException(void) {
  Thrown = "NullReferenceException";
  longjmp(Env, 1);
}
_Noreturn void throw_exception(void *Object) {
  Thrown = ((struct object *)Object)->Type;
  longjmp(Env, 1);
}
void Object__ctor(void *Self) { (void)Self; }
void *Counter__new(void) { return &ACounter; }
void *InvalidOperationException__new(void *Message) {
  (void)Message;
  return &AFailure;
}
void Console__WriteLine(void *Text) {
  const uint16_t *Units = Text;
  size_t N = 0;
  for (; Units[N] && N + 1 < sizeof(Out); ++N)
    Out[N] = (char)Units[N];
  Out[N] = 0;
}
)";

/// The calls the test makes (gen_expect.py), each printing its result.
const char *const Calls = R"(
int main(void) {
  L__cctor();
  if (!setjmp(Env)) { printf("0 %lld\n", (long long)(L__Add(2147483647, 1))); } else printf("0 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("1 %lld\n", (long long)(L__Add(-5, 3))); } else printf("1 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("2 %lld\n", (long long)(L__AddChecked(2147483647, 1))); } else printf("2 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("3 %lld\n", (long long)(L__AddChecked(1, 2))); } else printf("3 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("4 %lld\n", (long long)(L__Div(7, -2))); } else printf("4 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("5 %lld\n", (long long)(L__Div(INT32_MIN, -1))); } else printf("5 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("6 %lld\n", (long long)(L__Div(5, 0))); } else printf("6 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("7 %lld\n", (long long)(L__Rem(7, -2))); } else printf("7 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("8 %lld\n", (long long)(L__Rem(INT32_MIN, -1))); } else printf("8 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("9 %lld\n", (long long)(L__Rem(1, 0))); } else printf("9 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("10 %llu\n", (unsigned long long)(L__DivU(4294967295u, 2u))); } else printf("10 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("11 %lld\n", (long long)(L__MulChecked(4611686018427387904ll, 2))); } else printf("11 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("12 %lld\n", (long long)(L__MulChecked(-3037000499ll, 3037000499ll))); } else printf("12 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("13 %llu\n", (unsigned long long)(L__SubChecked(1, 2))); } else printf("13 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("14 %llu\n", (unsigned long long)(L__SubChecked(5, 3))); } else printf("14 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("15 %lld\n", (long long)(L__Widen(-1, 4294967296ll))); } else printf("15 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("16 %lld\n", (long long)(L__ShiftNative(1, 65))); } else printf("16 x:%s\n", Thrown);
  if (!setjmp(Env)) { { float R = L__Remainder(5.5f, 2.0f); uint32_t B; memcpy(&B, &R, 4); if (R != R) printf("17 nan\n"); else printf("17 %08x\n", B); } } else printf("17 x:%s\n", Thrown);
  if (!setjmp(Env)) { { float R = L__Remainder(-5.5f, 2.0f); uint32_t B; memcpy(&B, &R, 4); if (R != R) printf("18 nan\n"); else printf("18 %08x\n", B); } } else printf("18 x:%s\n", Thrown);
  if (!setjmp(Env)) { { float R = L__Remainder(1.0f, 0.0f); uint32_t B; memcpy(&B, &R, 4); if (R != R) printf("19 nan\n"); else printf("19 %08x\n", B); } } else printf("19 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("20 %lld\n", (long long)(L__ToInt(1e10))); } else printf("20 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("21 %lld\n", (long long)(L__ToInt(-1e10))); } else printf("21 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("22 %lld\n", (long long)(L__ToInt(NAN))); } else printf("22 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("23 %lld\n", (long long)(L__ToInt(-2.9))); } else printf("23 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("24 %lld\n", (long long)(L__ToIntChecked(2147483648.0))); } else printf("24 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("25 %lld\n", (long long)(L__ToIntChecked(-2147483648.9))); } else printf("25 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("26 %lld\n", (long long)(L__ToIntChecked(NAN))); } else printf("26 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("27 %llu\n", (unsigned long long)(L__ToByte(300.7))); } else printf("27 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("28 %llu\n", (unsigned long long)(L__ToByte(-1.0))); } else printf("28 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("29 %llu\n", (unsigned long long)(L__ToByte(1e10))); } else printf("29 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("30 %llu\n", (unsigned long long)(L__ToUInt(-1.0f))); } else printf("30 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("31 %llu\n", (unsigned long long)(L__ToUInt(4294967296.0f))); } else printf("31 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("32 %llu\n", (unsigned long long)(L__ToUInt(3.5f))); } else printf("32 x:%s\n", Thrown);
  if (!setjmp(Env)) { { double R = L__FromULong(18446744073709551615ull); uint64_t B; memcpy(&B, &R, 8); if (R != R) printf("33 nan\n"); else printf("33 %016llx\n", (unsigned long long)B); } } else printf("33 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("34 %lld\n", (long long)(L__ToShortChecked(32768))); } else printf("34 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("35 %lld\n", (long long)(L__ToShortChecked(-32768))); } else printf("35 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("36 %d\n", (L__Less(NAN, 1.0)) ? 1 : 0); } else printf("36 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("37 %d\n", (L__Less(1.0, 2.0)) ? 1 : 0); } else printf("37 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("38 %lld\n", (long long)(L__AtLeast(NAN, 1.0))); } else printf("38 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("39 %lld\n", (long long)(L__AtLeast(2.0, 1.0))); } else printf("39 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("40 %lld\n", (long long)(L__Below(4294967295u, 1u))); } else printf("40 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("41 %lld\n", (long long)(L__Below(1u, 4294967295u))); } else printf("41 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("42 %lld\n", (long long)(L__Pick(0))); } else printf("42 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("43 %lld\n", (long long)(L__Pick(4))); } else printf("43 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("44 %lld\n", (long long)(L__Pick(3))); } else printf("44 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("45 %lld\n", (long long)(L__Pick(-1))); } else printf("45 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("46 %lld\n", (long long)(L__Sum(100))); } else printf("46 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("47 %lld\n", (long long)(L__Fib(20))); } else printf("47 x:%s\n", Thrown);
  if (!setjmp(Env)) { { double R = L__CallMany(1, 0.5); uint64_t B; memcpy(&B, &R, 8); if (R != R) printf("48 nan\n"); else printf("48 %016llx\n", (unsigned long long)B); } } else printf("48 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("49 %lld\n", (long long)(L__Count(5))); } else printf("49 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("50 %lld\n", (long long)(L__Count(7))); } else printf("50 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("51 %lld\n", (long long)(L__Store(300))); } else printf("51 x:%s\n", Thrown);
  if (!setjmp(Env)) { { double R = L__Scaled(2.0); uint64_t B; memcpy(&B, &R, 8); if (R != R) printf("52 nan\n"); else printf("52 %016llx\n", (unsigned long long)B); } } else printf("52 x:%s\n", Thrown);
  if (!setjmp(Env)) { L__SetReady(9); printf("53 void\n"); } else printf("53 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("54 %lld\n", (long long)(L__Ready())); } else printf("54 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("55 %llu\n", (unsigned long long)(L__Next(200))); } else printf("55 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("56 %llu\n", (unsigned long long)(L__Next(1))); } else printf("56 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("57 %lld\n", (long long)(L__Doubled(21))); } else printf("57 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("58 %lld\n", (long long)(L__Use(NULL, 1))); } else printf("58 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("59 %lld\n", (long long)(L__Use(&ACounter, 4))); } else printf("59 x:%s\n", Thrown);
  if (!setjmp(Env)) { L__Hello(); printf("60 out:%s\n", Out); } else printf("60 x:%s\n", Thrown);
  if (!setjmp(Env)) { L__Fail(NULL); printf("61 void\n"); } else printf("61 x:%s\n", Thrown);
  return 0;
}
)";

/// What .NET 10 prints for the same calls: an integer in decimal, a
/// float's bits in hex (nan for any NaN), x:<exception> for a throw.
const char *const Expected = R"(0 -2147483648
1 -2
2 x:OverflowException
3 3
4 -3
5 x:OverflowException
6 x:DivideByZeroException
7 1
8 x:OverflowException
9 x:DivideByZeroException
10 2147483647
11 x:OverflowException
12 -9223372030926249001
13 x:OverflowException
14 2
15 4294967295
16 2
17 3fc00000
18 bfc00000
19 nan
20 2147483647
21 -2147483648
22 0
23 -2
24 x:OverflowException
25 -2147483648
26 x:OverflowException
27 44
28 255
29 255
30 0
31 4294967295
32 3
33 43f0000000000000
34 x:OverflowException
35 -32768
36 0
37 1
38 2
39 1
40 0
41 1
42 10
43 50
44 -1
45 -1
46 4950
47 6765
48 4096580000000000
49 5
50 12
51 44
52 4008000000000000
53 void
54 9
55 0
56 2
57 42
58 x:NullReferenceException
59 8
60 out:hello, CIL
61 x:InvalidOperationException
)";

} // namespace

TEST(CILRecovery, TheCComputesWhatTheRuntimeComputes) {
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::vector<uint8_t> Bytes = fixture();
  ASSERT_FALSE(Bytes.empty());
  auto Result = neverd::recoverCILSource(Bytes);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  const std::string Unit = Result->Source + Runtime + Calls;
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level.str());
    Program P(Compiler);
    ASSERT_TRUE(P.build(Unit, Level)) << P.Error << "\n" << Unit;
    const auto Printed = P.run();
    ASSERT_TRUE(Printed) << P.Error;
    EXPECT_EQ(*Printed, Expected);
  }
}

TEST(CILRecovery, MethodsItCannotLowerAreNamedNotGuessed) {
  const std::vector<uint8_t> Bytes = fixture();
  ASSERT_FALSE(Bytes.empty());
  auto Result = neverd::recoverCILSource(Bytes);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  ASSERT_EQ(Result->Methods.size(), 41u);
  for (const auto &M : Result->Methods) {
    SCOPED_TRACE(M.FullName);
    EXPECT_TRUE(M.HasBody);
    EXPECT_EQ(M.Entry, neverd::va_t(M.Row) << 32);
    if (M.Name == "L__Guarded") {
      EXPECT_EQ(M.FullName, "L::Guarded");
      EXPECT_NE(M.Refusal.find("exception handling clauses are not lowered"),
                std::string::npos)
          << M.Refusal;
    } else if (M.Name == "L__Read") {
      EXPECT_NE(M.Refusal.find("ldfld is not lowered yet"), std::string::npos)
          << M.Refusal;
    } else {
      EXPECT_TRUE(M.Refusal.empty()) << M.Refusal;
    }
  }
  const std::string &C = Result->Source;
  EXPECT_EQ(C.find("L__Guarded("), std::string::npos);
  EXPECT_EQ(C.find("L__Read("), std::string::npos);
  // Signatures read as C#'s: an enum is its underlying byte.
  EXPECT_NE(C.find("int32_t L__Add(int32_t a0, int32_t a1)"), std::string::npos)
      << C;
  EXPECT_NE(C.find("uint8_t L__Next(uint8_t a0)"), std::string::npos) << C;
}

TEST(CILRecovery, ThrowsEndThePathsTheyAreOn) {
  const std::vector<uint8_t> Bytes = fixture();
  ASSERT_FALSE(Bytes.empty());
  auto Result = neverd::recoverCILSource(Bytes);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  const std::string &C = Result->Source;
  // The throw helpers do not return, and a method every path of which
  // throws does not either.
  for (const char *Helper :
       {"throw_DivideByZeroException(void)", "throw_OverflowException(void)",
        "throw_NullReferenceException(void)", "throw_exception(void*)"})
    EXPECT_NE(
        C.find(std::string("extern __attribute__((noreturn)) void ") + Helper),
        std::string::npos)
        << Helper << "\n"
        << C;
  EXPECT_NE(C.find("_Noreturn void L__Fail("), std::string::npos) << C;
  // A volatile write releases, as a volatile read acquires.
  EXPECT_NE(C.find("neverd_mem_store_release_i32((uintptr_t)&L__ready, a0)"),
            std::string::npos)
      << C;
  EXPECT_NE(C.find("neverd_mem_load_acquire_i32((uintptr_t)&L__ready)"),
            std::string::npos)
      << C;
}

TEST(CILRecovery, NativeIntegersOfA32BitAssemblyAreLeftOut) {
  // The fixture as an assembly that runs only in a 32-bit process: its CLI
  // header's flags (at 16 in the header) say 32BITREQUIRED.
  std::vector<uint8_t> Bytes = fixture();
  ASSERT_FALSE(Bytes.empty());
  const auto Read32 = [&](size_t At) {
    return uint32_t(Bytes[At]) | uint32_t(Bytes[At + 1]) << 8 |
           uint32_t(Bytes[At + 2]) << 16 | uint32_t(Bytes[At + 3]) << 24;
  };
  const size_t PE = Read32(0x3C), Optional = PE + 24;
  const unsigned OptionalBytes = Bytes[PE + 20] | Bytes[PE + 21] << 8;
  const bool Plus = (Bytes[Optional] | Bytes[Optional + 1] << 8) == 0x20B;
  const uint32_t Header = Read32(Optional + (Plus ? 112 : 96) + 8 * 14);
  const unsigned Sections = Bytes[PE + 6] | Bytes[PE + 7] << 8;
  std::optional<size_t> Flags;
  for (unsigned K = 0; K < Sections; ++K) {
    const size_t Row = Optional + OptionalBytes + 40 * K;
    const uint32_t Address = Read32(Row + 12), Size = Read32(Row + 16);
    if (Header >= Address && Header < Address + Size)
      Flags = Read32(Row + 20) + (Header - Address) + 16;
  }
  ASSERT_TRUE(Flags);
  Bytes[*Flags] |= 0x2;
  auto Result = neverd::recoverCILSource(Bytes);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  for (const auto &M : Result->Methods) {
    if (M.Name == "L__ShiftNative")
      EXPECT_NE(M.Refusal.find("32-bit process"), std::string::npos)
          << M.Refusal;
    if (M.Name == "L__Add")
      EXPECT_TRUE(M.Refusal.empty()) << M.Refusal;
  }
}

TEST(CILRecovery, AFileThatIsNoAssemblyFails) {
  const std::vector<uint8_t> NotPE = {'M', 'Z', 0, 0, 1, 2, 3};
  auto Result = neverd::recoverCILSource(NotPE);
  ASSERT_FALSE(bool(Result));
  EXPECT_NE(llvm::toString(Result.takeError()).find("CLI assembly"),
            std::string::npos);
}
