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

#include "neverd/lift/CIL/CILLowering.h"
#include "neverd/loader/CIL/CILMetadata.h"
#include "neverd/loader/CIL/CILReferences.h"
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

std::filesystem::path inputs() {
  return std::filesystem::path(__FILE__).parent_path() / "../../Inputs/cil";
}

std::vector<uint8_t> fixture(const char *Name = "Methods.dll") {
  const auto Path = inputs() / Name;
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
    // The Windows CRT writes redirected stdout with CRLF line endings.
    // Preserve standalone carriage returns and the final newline check.
    std::string Text = (*Printed)->getBuffer().str();
    for (auto At = Text.find("\r\n"); At != std::string::npos;
         At = Text.find("\r\n", At + 1))
      Text.erase(At, 1);
    return Text;
  }

  std::string Error;

private:
  std::string Compiler;
  llvm::SmallString<128> Source, Binary, Output;
};

/// What the runtime provides, for the C to call: the throw helpers raise
/// by a jump back to the call that is running; an object names its type
/// before its fields, an array holds its length before its elements; the
/// dispatch, the type tests and a delegate's call go by those names; and
/// Console.WriteLine keeps its text.
const char *const Runtime = R"(
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static jmp_buf Env;
static const char *Thrown;
static char Out[64];
static _Noreturn void raise(const char *Name) {
  Thrown = Name;
  longjmp(Env, 1);
}
_Noreturn void throw_DivideByZeroException(void) {
  raise("DivideByZeroException");
}
_Noreturn void throw_OverflowException(void) { raise("OverflowException"); }
_Noreturn void throw_NullReferenceException(void) {
  raise("NullReferenceException");
}
_Noreturn void throw_IndexOutOfRangeException(void) {
  raise("IndexOutOfRangeException");
}
static void *allocate(const char *Type, size_t Bytes) {
  char *P = calloc(1, 16 + Bytes);
  if (!P)
    raise("OutOfMemoryException");
  *(const char **)P = Type;
  return P + 16;
}
static const char *typeOf(void *Object) {
  return *(const char **)((char *)Object - 16);
}
_Noreturn void throw_exception(void *Object) { raise(typeOf(Object)); }
void Object__ctor(void *Self) { (void)Self; }
void *Counter__new(void) { return allocate("Counter", 0); }
void *Holder__new(void) {
  void *O = allocate("Holder", 64);
  Holder__ctor(O);
  return O;
}
void *Shape__new(void) {
  void *O = allocate("Shape", 64);
  Shape__ctor(O);
  return O;
}
void *Square__new(void) {
  void *O = allocate("Square", 64);
  Square__ctor(O);
  return O;
}
void *InvalidOperationException__new(void *Message) {
  (void)Message;
  return allocate("InvalidOperationException", 0);
}
int32_t Shape__Corners__virtual(void *O) {
  if (!O)
    throw_NullReferenceException();
  return strcmp(typeOf(O), "Square") ? Shape__Corners(O) : Square__Corners(O);
}
void *Square__isinst(void *O) {
  return O && !strcmp(typeOf(O), "Square") ? O : NULL;
}
void *Square__castclass(void *O) {
  if (O && strcmp(typeOf(O), "Square"))
    raise("InvalidCastException");
  return O;
}
struct op {
  void *Target;
  int64_t Method;
};
void *Op__new(void *Target, int64_t Method) {
  struct op *D = allocate("Op", sizeof(struct op));
  D->Target = Target;
  D->Method = Method;
  return D;
}
int32_t Op__Invoke__virtual(void *D, int32_t A) {
  if (!D)
    throw_NullReferenceException();
  const struct op *Call = D;
  return ((int32_t(*)(int32_t))(intptr_t)Call->Method)(A);
}
static void *array(int64_t Length, size_t Bytes, const char *Type) {
  if (Length > 1024)
    raise("OutOfMemoryException");
  int64_t *A = allocate(Type, 8 + (size_t)Length * Bytes);
  *A = Length;
  return A;
}
void *Int16__newarr(int64_t N) { return array(N, 2, "short[]"); }
void *Int32__newarr(int64_t N) { return array(N, 4, "int[]"); }
void *Square__newarr(int64_t N) { return array(N, 8, "Square[]"); }
void check_array_store(void *A, void *O) {
  if (O && !(!strcmp(typeOf(A), "Square[]") && !strcmp(typeOf(O), "Square")))
    raise("ArrayTypeMismatchException");
}
static void *boxed(const void *Value, size_t Bytes, const char *Type) {
  void *O = allocate(Type, Bytes);
  memcpy(O, Value, Bytes);
  return O;
}
static void *unboxed(void *O, const char *Type) {
  if (!O)
    raise("NullReferenceException");
  if (strcmp(typeOf(O), Type))
    raise("InvalidCastException");
  return O;
}
void *Int32__box(void *V) { return boxed(V, 4, "Int32"); }
void *Int32__unbox(void *O) { return unboxed(O, "Int32"); }
void *Int32__isinst(void *O) {
  return O && !strcmp(typeOf(O), "Int32") ? O : NULL;
}
// Mode's box, which a constrained call of the GetHashCode Mode does not
// override makes, and Object's, which hashes an enum as its value.
void *Mode__box(void *V) { return boxed(V, 1, "Mode"); }
int32_t Object__GetHashCode(void *Self) {
  if (!Self)
    raise("NullReferenceException");
  if (!strcmp(typeOf(Self), "Mode"))
    return *(uint8_t *)unboxed(Self, "Mode");
  return 0;
}
void *Pair__box(void *V) { return boxed(V, 16, "Pair"); }
void *Pair__unbox(void *O) { return unboxed(O, "Pair"); }
void *Pair__newarr(int64_t N) { return array(N, 16, "Pair[]"); }
// L::Same's instance for int, which the C calls: a generic method's
// instances are the runtime's, as the C leaves the method out.
int32_t L__Same_Int32(int32_t X) { return X; }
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
  if (!setjmp(Env)) { printf("59 %lld\n", (long long)(L__Use(Counter__Make(), 4))); } else printf("59 x:%s\n", Thrown);
  if (!setjmp(Env)) { L__Hello(); printf("60 out:%s\n", Out); } else printf("60 x:%s\n", Thrown);
  if (!setjmp(Env)) { L__Fail(NULL); printf("61 void\n"); } else printf("61 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("62 %lld\n", (long long)(L__Read(NULL))); } else printf("62 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("63 %lld\n", (long long)(L__Kept(-7))); } else printf("63 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("64 %lld\n", (long long)(L__Fields(7))); } else printf("64 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("65 %lld\n", (long long)(L__Fields(300))); } else printf("65 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("66 %lld\n", (long long)(L__Corners(Square__new()))); } else printf("66 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("67 %lld\n", (long long)(L__Corners(Shape__new()))); } else printf("67 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("68 %lld\n", (long long)(L__Corners(NULL))); } else printf("68 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("69 %lld\n", (long long)(L__IsSquare(Square__new()))); } else printf("69 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("70 %lld\n", (long long)(L__IsSquare(Counter__new()))); } else printf("70 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("71 %lld\n", (long long)(L__IsSquare(NULL))); } else printf("71 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("72 %lld\n", (long long)(L__AreaOf(L__MakeSquare(5)))); } else printf("72 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("73 %lld\n", (long long)(L__AreaOf(Counter__new()))); } else printf("73 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("74 %lld\n", (long long)(L__AreaOf(NULL))); } else printf("74 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("75 %lld\n", (long long)(L__Apply(20))); } else printf("75 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("76 %lld\n", (long long)(L__Squares(10))); } else printf("76 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("77 %lld\n", (long long)(L__Squares(0))); } else printf("77 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("78 %lld\n", (long long)(L__Squares(-1))); } else printf("78 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("79 %lld\n", (long long)(L__At(3, 2))); } else printf("79 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("80 %lld\n", (long long)(L__At(3, 3))); } else printf("80 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("81 %lld\n", (long long)(L__At(3, -1))); } else printf("81 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("82 %lld\n", (long long)(L__At(-2, 0))); } else printf("82 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("83 %lld\n", (long long)(L__Bump(1))); } else printf("83 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("84 %lld\n", (long long)(L__Bump(2))); } else printf("84 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("85 %lld\n", (long long)(L__StoreShape(0))); } else printf("85 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("86 %lld\n", (long long)(L__StoreShape(1))); } else printf("86 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("87 %lld\n", (long long)(L__RefLocal(-4))); } else printf("87 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("88 %lld\n", (long long)(L__RefArgument(2147483646))); } else printf("88 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("89 %lld\n", (long long)(L__OutLocal(-1073741825))); } else printf("89 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("90 %lld\n", (long long)(L__Swapped(300, 7))); } else printf("90 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("91 %lld\n", (long long)(L__RefCount(5))); } else printf("91 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("92 %lld\n", (long long)(L__RefCount(0))); } else printf("92 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("93 %lld\n", (long long)(L__Pairs(4))); } else printf("93 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("94 %lld\n", (long long)(L__Pairs(-2000000000))); } else printf("94 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("95 %lld\n", (long long)(L__Boxed(41))); } else printf("95 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("96 %lld\n", (long long)(L__Unboxed(L__BoxPair(9)))); } else printf("96 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("97 %lld\n", (long long)(L__Unboxed(NULL))); } else printf("97 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("98 %lld\n", (long long)(L__Unboxed(Counter__new()))); } else printf("98 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("99 %lld\n", (long long)(L__SameInt(21))); } else printf("99 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("100 %lld\n", (long long)(L__ModeHash(200))); } else printf("100 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("101 %lld\n", (long long)(L__ModeHash(1))); } else printf("101 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("102 %lld\n", (long long)(L__Narrow(-5))); } else printf("102 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("103 %lld\n", (long long)(L__Narrow(3))); } else printf("103 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("104 %lld\n", (long long)(L__Narrow(40))); } else printf("104 x:%s\n", Thrown);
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
62 x:NullReferenceException
63 -7
64 63
65 90344
66 4
67 0
68 x:NullReferenceException
69 1
70 0
71 0
72 25
73 x:InvalidCastException
74 x:NullReferenceException
75 61
76 285
77 0
78 x:OverflowException
79 0
80 x:IndexOutOfRangeException
81 x:IndexOutOfRangeException
82 x:OverflowException
83 5
84 x:IndexOutOfRangeException
85 x:ArrayTypeMismatchException
86 1
87 -1
88 -2147483644
89 -2147483650
90 7044
91 15
92 0
93 16012
94 -7999999999988
95 42
96 -9
97 x:NullReferenceException
98 x:InvalidCastException
99 42
100 200
101 1
102 -5093
103 3115
104 -25427
)";

/// What the runtime provides for references/Uses.dll's C, and the calls
/// the test makes.
const char *const UsesProgram = R"(
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
static jmp_buf Env;
static const char *Thrown;
static _Noreturn void raise(const char *Name) {
  Thrown = Name;
  longjmp(Env, 1);
}
_Noreturn void throw_NullReferenceException(void) {
  raise("NullReferenceException");
}
void Animal__ctor(void *Self) { (void)Self; }
// Animal's Sound itself, which Dog's override calls (a base call), and its
// dispatch on the object's type; Paws, which no type overrides, is one
// function however it is called.
int32_t Animal__Sound__nonvirtual(void *Self) { return *(int32_t *)Self + 1; }
int32_t Animal__Paws(void *Self) { return *(int32_t *)Self * 2; }
int32_t Animal__Sound(void *Self) {
  if (!Self)
    raise("NullReferenceException");
  return Dog__Sound(Self);
}
void Opt_Int32__ctor(void *Self, int32_t Value) {
  *(uint8_t *)Self = 1;
  *(int32_t *)((char *)Self + 4) = Value;
}
int32_t Opt_Int32__Or(void *Self, int32_t Other) {
  return *(uint8_t *)Self ? *(int32_t *)((char *)Self + 4) : Other;
}
void *Dog__new(void) {
  void *O = calloc(1, 64);
  if (!O)
    raise("OutOfMemoryException");
  Dog__ctor(O);
  return O;
}
int main(void) {
  if (!setjmp(Env)) { printf("0 %lld\n", (long long)(U__Up(255))); } else printf("0 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("1 %lld\n", (long long)(U__Up(1))); } else printf("1 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("2 %lld\n", (long long)(U__Widen(1099511627776ll))); } else printf("2 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("3 %lld\n", (long long)(U__Widen(-1))); } else printf("3 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("4 %lld\n", (long long)(U__Twice(-5))); } else printf("4 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("5 %lld\n", (long long)(U__Twice(7))); } else printf("5 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("6 %lld\n", (long long)(U__Fields(7))); } else printf("6 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("7 %lld\n", (long long)(U__Fields(300))); } else printf("7 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("8 %lld\n", (long long)(U__Legs(NULL))); } else printf("8 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("9 %lld\n", (long long)(U__Legs(Dog__new()))); } else printf("9 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("10 %lld\n", (long long)(U__Plain(4))); } else printf("10 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("11 %lld\n", (long long)(U__AreaOf(7))); } else printf("11 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("12 %lld\n", (long long)(U__Pick(5))); } else printf("12 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("13 %lld\n", (long long)(U__Pick(-5))); } else printf("13 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("14 %lld\n", (long long)(U__Woof(4))); } else printf("14 x:%s\n", Thrown);
  if (!setjmp(Env)) { printf("15 %lld\n", (long long)(U__Walk(3))); } else printf("15 x:%s\n", Thrown);
  return 0;
}
)";

/// What .NET 10 prints for the same calls.
const char *const UsesExpected = R"(0 0
1 2
2 1099511627777
3 0
4 -10
5 14
6 35
7 1244
8 x:NullReferenceException
9 0
10 12
11 21
12 105
13 -1
14 52
15 7
)";

/// The refusal of \p Method of \p Result, or none for a method it does not
/// hold.
std::optional<std::string> refusalOf(const neverd::CILRecoveryResult &Result,
                                     llvm::StringRef Method) {
  for (const auto &M : Result.Methods)
    if (M.FullName == Method)
      return M.Refusal;
  return std::nullopt;
}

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
  ASSERT_EQ(Result->Methods.size(), 84u);
  for (const auto &M : Result->Methods) {
    SCOPED_TRACE(M.FullName);
    // The runtime provides a delegate's methods.
    EXPECT_EQ(M.HasBody, !llvm::StringRef(M.FullName).starts_with("Op::"));
    EXPECT_EQ(M.Entry, neverd::va_t(M.Row) << 32);
    if (M.Name == "L__Guarded") {
      EXPECT_EQ(M.FullName, "L::Guarded");
      EXPECT_NE(M.Refusal.find("exception handling clauses are not lowered"),
                std::string::npos)
          << M.Refusal;
    } else if (M.Name == "L__Same") {
      EXPECT_NE(M.Refusal.find("a generic method is not lowered yet"),
                std::string::npos)
          << M.Refusal;
    } else {
      EXPECT_TRUE(M.Refusal.empty()) << M.Refusal;
    }
  }
  const std::string &C = Result->Source;
  EXPECT_EQ(C.find("L__Guarded("), std::string::npos);
  EXPECT_EQ(C.find("L__Same("), std::string::npos);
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
        "throw_NullReferenceException(void)",
        "throw_IndexOutOfRangeException(void)", "throw_exception(void*)"})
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
  const auto Refusal = refusalOf(*Result, "L::ShiftNative");
  ASSERT_TRUE(Refusal);
  EXPECT_NE(Refusal->find("32-bit process"), std::string::npos) << *Refusal;
  // Pair has fixed-width fields and passes both as a result and an argument.
  for (const char *Method : {"L::Add", "L::MakePair", "L::PairSum"})
    EXPECT_EQ(refusalOf(*Result, Method), std::string()) << Method;
}

TEST(CILRecovery, AFileThatIsNoAssemblyFails) {
  const std::vector<uint8_t> NotPE = {'M', 'Z', 0, 0, 1, 2, 3};
  auto Result = neverd::recoverCILSource(NotPE);
  ASSERT_FALSE(bool(Result));
  EXPECT_NE(llvm::toString(Result.takeError()).find("CLI assembly"),
            std::string::npos);
}

TEST(CILRecovery, AnotherAssemblysTypesAreAsTheAssembliesItReferencesSay) {
  // Uses.dll names its types in Facade, whose forwarders send them to Core:
  // Core says an enum's underlying integer, a class's fields and their
  // offsets, its private one included.
  const std::vector<uint8_t> Bytes = fixture("references/Uses.dll");
  ASSERT_FALSE(Bytes.empty());
  auto Result = neverd::recoverCILSource(Bytes, {inputs() / "references"});
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  for (const auto &M : Result->Methods) {
    SCOPED_TRACE(M.FullName);
    EXPECT_TRUE(M.Refusal.empty()) << M.Refusal;
  }
  const std::string &C = Result->Source;
  EXPECT_NE(C.find("uint8_t U__Up(uint8_t a0)"), std::string::npos) << C;
  EXPECT_NE(C.find("int64_t U__Widen(int64_t a0)"), std::string::npos) << C;
  EXPECT_NE(C.find("int32_t U__Twice(int16_t a0)"), std::string::npos) << C;
  // A non-virtual call calls a method a type may override as it is, and
  // one no type overrides as a virtual call would.
  EXPECT_NE(C.find("Animal__Sound__nonvirtual("), std::string::npos) << C;
  EXPECT_NE(C.find("Animal__Paws("), std::string::npos) << C;
  EXPECT_EQ(C.find("Animal__Paws__nonvirtual"), std::string::npos) << C;
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level.str());
    Program P(Compiler);
    ASSERT_TRUE(P.build(C + UsesProgram, Level)) << P.Error << "\n" << C;
    const auto Printed = P.run();
    ASSERT_TRUE(Printed) << P.Error;
    EXPECT_EQ(*Printed, UsesExpected);
  }
}

TEST(CILRecovery, WithoutItsReferencesAnotherAssemblysTypesAreLeftOut) {
  const std::vector<uint8_t> Bytes = fixture("references/Uses.dll");
  ASSERT_FALSE(Bytes.empty());
  auto Result = neverd::recoverCILSource(Bytes);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  for (const char *Method : {"U::Up", "U::Widen", "U::Twice"})
    EXPECT_NE(refusalOf(*Result, Method)
                  .value_or("")
                  .find("another assembly's value type"),
              std::string::npos)
        << Method << ": " << refusalOf(*Result, Method).value_or("(none)");
  for (const char *Method : {"U::Fields", "U::Legs"})
    EXPECT_NE(
        refusalOf(*Result, Method)
            .value_or("")
            .find("a field of another assembly's type is not lowered yet"),
        std::string::npos)
        << Method << ": " << refusalOf(*Result, Method).value_or("(none)");
  for (const char *Method : {"U::Area", "U::AreaOf", "U::Pick"})
    EXPECT_NE(refusalOf(*Result, Method)
                  .value_or("")
                  .find("another assembly's value type"),
              std::string::npos)
        << Method << ": " << refusalOf(*Result, Method).value_or("(none)");
  EXPECT_EQ(refusalOf(*Result, "U::Plain"), std::string());
}

TEST(CILRecovery, AReferenceAssemblySaysEnumsButNotLayouts) {
  // A reference assembly keeps an enum's underlying field, but not a
  // class's private fields: the offsets it would give are not the class's.
  const std::vector<uint8_t> Bytes = fixture("references/Uses.dll");
  ASSERT_FALSE(Bytes.empty());
  auto Result =
      neverd::recoverCILSource(Bytes, {inputs() / "references" / "ref"});
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  for (const char *Method : {"U::Up", "U::Widen", "U::Twice", "U::Plain"})
    EXPECT_EQ(refusalOf(*Result, Method), std::string()) << Method;
  for (const char *Method : {"U::Fields", "U::Legs"})
    EXPECT_NE(refusalOf(*Result, Method)
                  .value_or("")
                  .find("a reference assembly's type"),
              std::string::npos)
        << Method << ": " << refusalOf(*Result, Method).value_or("(none)");
  for (const char *Method : {"U::Area", "U::AreaOf", "U::Pick"})
    EXPECT_NE(refusalOf(*Result, Method)
                  .value_or("")
                  .find("a reference assembly's value type"),
              std::string::npos)
        << Method << ": " << refusalOf(*Result, Method).value_or("(none)");
}

// constrained. T callvirt M calls what T makes of M, as the assembly that
// defines T says: Opt<int>, another assembly's value type with an Or of its
// own, implements Or, which the C calls through a stand-in; Animal, a
// class, is the object the address holds; without the references, Opt's
// methods are unknown and the call is refused.
TEST(CILRecovery, AConstrainedCallTakesWhatItsTypeMakesOfTheMethod) {
  using namespace neverd;
  using cil::Table;
  const std::vector<uint8_t> Bytes = fixture("references/Uses.dll");
  ASSERT_FALSE(Bytes.empty());
  auto M = cil::readMetadata(Bytes);
  ASSERT_TRUE(bool(M)) << llvm::toString(M.takeError());
  // The member references the fixture makes: Opt<int>::Or and Animal::Sound,
  // with the types that own them.
  uint32_t Or = 0, Sound = 0, Opt = 0, Animal = 0;
  for (uint32_t R = 1; R <= M->rows(Table::MemberRef); ++R) {
    auto Name = M->string(M->cell(Table::MemberRef, R, 1));
    ASSERT_TRUE(bool(Name)) << llvm::toString(Name.takeError());
    auto Parent = M->decode(cil::CodedIndex::MemberRefParent,
                            M->cell(Table::MemberRef, R, 0));
    ASSERT_TRUE(bool(Parent)) << llvm::toString(Parent.takeError());
    const uint32_t Owner = (uint32_t(Parent->Of) << 24) | Parent->Row;
    if (*Name == "Or") {
      Or = 0x0A000000 | R;
      Opt = Owner;
    } else if (*Name == "Sound") {
      Sound = 0x0A000000 | R;
      Animal = Owner;
    }
  }
  ASSERT_TRUE(Or && Sound && Opt && Animal);
  using Kind = cil::ObjectLayouts::ConstrainedCall::Kind;
  {
    const cil::ObjectLayouts Unknown(*M);
    EXPECT_EQ(Unknown.constrainedCall(Opt, Or).How, Kind::Refused);
  }
  cil::References Referenced({inputs() / "references"});
  M->Referenced = &Referenced;
  const cil::ObjectLayouts Layouts(*M);
  const auto &Implemented = Layouts.constrainedCall(Opt, Or);
  EXPECT_EQ(Implemented.How, Kind::Implemented) << Implemented.Why;
  EXPECT_EQ(Implemented.Address, cil::CILLayout::constrainedAddress(0));
  EXPECT_EQ(Layouts.constrainedCall(Animal, Sound).How, Kind::Reference);
  // Only a method of Object, ValueType or Enum is called on the value
  // boxed: Opt does not implement Animal's Sound, which a boxed copy would
  // take as no call of it does, so the call is refused.
  EXPECT_EQ(Layouts.constrainedCall(Opt, Sound).How, Kind::Refused);
}
