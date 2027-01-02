//===- SourceRegionProjectionTests.cpp - Execute both C writers -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Compare independent x64 and AArch64 fixtures with a scalar C oracle.
/// Neither source writer supplies the other writer's expected answer.
///
//===----------------------------------------------------------------------===//

#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/NdTypes.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <utility>

namespace {
using namespace neverd;

constexpr va_t Entry = 0x10000;
constexpr va_t Slot = 0x20000;

enum class Example { Swap, Calls, Guards };

// Each guard either jumps to another guard (or the return), or updates
// the value consumed by the next test. Instruction offsets are not part
// of the reference calculation.
struct Guard {
  unsigned Bit, Increment, Advance;
  bool JumpOnSet;
};
using Chain = std::array<Guard, 6>;

Chain guards(unsigned Seed) {
  std::minstd_rand Rng(Seed);
  Chain Steps;
  for (unsigned I = 0; I < Steps.size(); ++I) {
    const auto Remaining = unsigned(Steps.size()) - I;
    Steps[I] = {unsigned(Rng() % 8), 1 + unsigned(Rng() % 63),
                1 + unsigned(Rng() % std::min(3u, Remaining)), bool(Rng() % 2)};
  }
  return Steps;
}

void guardOracle(llvm::raw_ostream &Out, const Chain &Steps) {
  Out << "static const uint64_t answers[] = {\n";
  std::array<unsigned, std::tuple_size_v<Chain>> Seen{};
  for (unsigned Input = 0; Input < 256; ++Input) {
    unsigned Value = Input;
    for (unsigned I = 0; I < Steps.size();) {
      const auto &G = Steps[I];
      const bool Jump = bool(Value & (1u << G.Bit)) == G.JumpOnSet;
      Seen[I] |= Jump ? 1 : 2;
      if (!Jump)
        Value += G.Increment;
      I += Jump ? G.Advance : 1;
    }
    Out << Value << ", ";
  }
  for (auto Arms : Seen)
    EXPECT_EQ(Arms, 3u);
  Out << R"C(
};
int main(void) {
  uint64_t (*run)(uint64_t) = guard_chain;
  for (input = 0; input < sizeof(answers)/sizeof(answers[0]); ++input)
    check("guard return", answers[input], run(input));
  return 0;
}
)C";
}

struct Signatures : NullDebugContext {
  Example Kind;
  explicit Signatures(Example Kind) : Kind(Kind) {}

  std::optional<FunctionSym>
  resolvePrototype(llvm::StringRef Name) const override {
    if (Name != "sample_value")
      return std::nullopt;
    FunctionSym F;
    F.Name = Name.str();
    F.CallConv = DebugCallConv::Cdecl;
    F.ReturnType = NdType::makeInt(8, false);
    F.Params = {{"cell", NdType::makePtr()}};
    F.PrototypeFromHeader = true;
    F.PrototypeLibrary = "source-region-test";
    F.PortablePrototypeDeclaration = "uint64_t sample_value(void *cell)";
    return F;
  }

  std::optional<FunctionSym> resolveFunction(va_t Address) const override {
    if (Address == Slot && Kind == Example::Calls) {
      auto F = resolvePrototype("sample_value");
      F->Addr = Address;
      return F;
    }
    if (Address != Entry)
      return std::nullopt;
    FunctionSym F;
    F.Addr = Entry;
    // The entry uses the platform convention. Do not force an explicit
    // calling convention: LLVMC would bypass image regions for every row.
    const auto Word = NdType::makeInt(8, false);
    F.ReturnType = Word;
    if (Kind == Example::Calls) {
      F.Name = "observe_pair";
      F.Params = {{"cell", NdType::makePtr()}, {"value", Word}};
    } else if (Kind == Example::Swap) {
      F.Name = "swap_loop";
      F.Params = {{"x", Word}, {"y", Word}, {"n", Word}};
    } else {
      F.Name = "guard_chain";
      F.Params = {{"x", Word}};
    }
    return F;
  }
};

BinaryImage fixture(Arch A, const Signatures &Types, const Chain &Steps) {
  BinaryImage Image;
  Image.Arch = A;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Entry;
  Segment Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  auto Words = [&](std::initializer_list<uint32_t> Instructions) {
    for (auto W : Instructions)
      for (unsigned Byte = 0; Byte < 4; ++Byte)
        Text.Data.push_back(uint8_t(W >> (Byte * 8)));
  };

  if (Types.Kind == Example::Guards) {
    // Each decision occupies eight bytes on either ISA. The x64 jump
    // counts from the next instruction, TBZ/TBNZ from the current word.
    if (A == Arch::X64) {
      Text.Data = {0x48, 0x89, 0xF8}; // mov rax,rdi
      for (const Guard &G : Steps)
        Text.Data.insert(Text.Data.end(),
                         {0xA8, uint8_t(1u << G.Bit), // test al,mask
                          uint8_t(G.JumpOnSet ? 0x75 : 0x74),
                          uint8_t(8 * G.Advance - 4), 0x48, 0x83, 0xC0,
                          uint8_t(G.Increment)}); // add rax,imm8
      Text.Data.push_back(0xC3);
    } else {
      for (const Guard &G : Steps)
        Words({(G.JumpOnSet ? 0x37000000u : 0x36000000u) | (G.Bit << 19) |
                   ((2 * G.Advance) << 5),
               0x91000000u | (G.Increment << 10)}); // add x0,x0,#imm
      Words({0xD65F03C0});
    }
  } else if (Types.Kind == Example::Swap) {
    // Loop-carried swap. Only the old X may supply the next Y.
    if (A == Arch::X64)
      Text.Data = {0x48, 0x89, 0xF8,       // mov rax,rdi
                   0x48, 0x83, 0xE2, 7,    // and rdx,7
                   0x74, 0x0F,             // jz done
                   0x49, 0x89, 0xC0,       // loop: mov r8,rax
                   0x48, 0x89, 0xF0,       // mov rax,rsi
                   0x4C, 0x89, 0xC6,       // mov rsi,r8
                   0x48, 0x83, 0xEA, 1,    // sub rdx,1
                   0x75, 0xF1,             // jnz loop
                   0x48, 0x8D, 0x04, 0x70, // done: lea rax,[rax+2*rsi]
                   0xC3};                  // ret
    else
      Words({0x92400842, // and x2,x2,#7
             0xB40000C2, // cbz x2,done
             0xAA0003E3, // loop: mov x3,x0
             0xAA0103E0, // mov x0,x1
             0xAA0303E1, // mov x1,x3
             0xF1000442, // subs x2,x2,#1
             0x54FFFF81, // b.ne loop
             0x8B010400, // done: add x0,x0,x1,lsl #1
             0xD65F03C0});
  } else {
    // First guard can skip both writes. The second tests the *returned*
    // word, not the original argument. Both calls sample the same cell.
    if (A == Arch::X64)
      Text.Data = {0x53,                         // push rbx
                   0x48, 0x89, 0xFB,             // mov rbx,rdi
                   0x48, 0x89, 0xF0,             // mov rax,rsi
                   0xA8, 1,    0x74, 0x1D,       // test al,1; jz done
                   0x48, 0x89, 3,                // mov [rbx],rax
                   0xFF, 0x15, 0xEC, 0xFF, 0, 0, // call [Slot]
                   0xA8, 2,    0x74, 0x10,       // test al,2; jz done
                   0x48, 0x83, 0xC0, 5,          // add rax,5
                   0x48, 0x89, 3,                // mov [rbx],rax
                   0x48, 0x89, 0xDF,             // mov rdi,rbx
                   0xFF, 0x15, 0xD8, 0xFF, 0, 0, // call [Slot]
                   0x5B, 0xC3};                  // done: pop rbx; ret
    else
      Words({0xA9BF7BF3,                         // stp x19,x30,[sp,#-16]!
             0xAA0003F3,                         // mov x19,x0
             0xAA0103E0,                         // mov x0,x1
             0x360001A0,                         // tbz w0,#0,done
             0xF9000260,                         // str x0,[x19]
             0xAA1303E0,                         // mov x0,x19
             0x90000090, 0xF9400210, 0xD63F0200, // blr [Slot]
             0x360800E0,                         // tbz w0,#1,done
             0x91001408,                         // add x8,x0,#5
             0xF9000268,                         // str x8,[x19]
             0xAA1303E0,                         // mov x0,x19
             0x90000090, 0xF9400210, 0xD63F0200, // blr [Slot]
             0xA8C17BF3,                         // done: ldp x19,x30,[sp],#16
             0xD65F03C0});
  }
  Text.Size = Text.FileSz = Text.Data.size();
  Image.Segments.push_back(std::move(Text));
  if (Types.Kind == Example::Calls) {
    Segment Table;
    Table.Name = ".got";
    Table.VA = Slot;
    Table.Size = Table.FileSz = 8;
    Table.Flags = SegmentFlags::Readable;
    Table.Data.resize(8);
    Image.Segments.push_back(std::move(Table));
    Import Observer;
    Observer.IATAddr = Slot;
    Observer.Name = "sample_value";
    Image.Imports.push_back(std::move(Observer));
    EXPECT_TRUE(Image.recordImportStorageSlot(
        Slot, "sample_value", 0, ImportStorageEvidence::LoaderBind));
  }
  auto Function = Symbol::makeFunc(Entry);
  Function.Name = Types.resolveFunction(Entry)->Name;
  Image.Symbols.push_back(std::move(Function));
  return Image;
}

constexpr auto Check = R"C(
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
static uint64_t input;
static void check(const char *what, uint64_t want, uint64_t got) {
  if (want == got) return;
  fprintf(stderr, "input=%llu %s: expected 0x%llx, got 0x%llx\n",
          (unsigned long long)input, what,
          (unsigned long long)want, (unsigned long long)got);
  exit(1);
}
)C";

constexpr auto Swap = R"C(
int main(void) {
  uint64_t (*run)(uint64_t, uint64_t, uint64_t) = swap_loop;
  const uint64_t words[] = {0, 1, 7, UINT64_C(1) << 63, UINT64_MAX};
  for (input = 0; input < 400; ++input) {
    uint64_t x = words[input / 80], y = words[(input / 16) % 5];
    uint64_t n = input % 16;
    uint64_t expected = (n & 1) ? y + 2*x : x + 2*y;
    check("loop return", expected, run(x, y, n));
  }
  return 0;
}
)C";

constexpr auto Observer = R"C(
#ifdef __APPLE__
// A retained ELF import slot names the raw symbol, while a Darwin C call
// uses the leading underscore. Both must designate the same observer.
__asm__(".globl sample_value\n.set sample_value, _sample_value");
#endif
static uint64_t cell, calls, expected[2];
uint64_t sample_value(void *p) {
  check("call pointer", 1, p == &cell);
  check("extra call", 1, calls < 2);
  check(calls ? "write before call 2" : "write before call 1",
        expected[calls], cell);
  ++calls;
  uint64_t v = cell;
  cell = ~v; // The next store must replace this, not reuse an old word.
  return v ^ 2;
}
int main(void) {
  uint64_t (*run)(void *, uint64_t) = observe_pair;
  for (input = 0; input < 256; ++input) {
    uint64_t v = input < 128 ? input : input | (UINT64_MAX << 8);
    uint64_t count = !(v & 1) ? 0 : (v & 2) ? 1 : 2;
    expected[0] = v;
    expected[1] = (v ^ 2) + 5;
    cell = 99;
    calls = 0;
    uint64_t got = run(&cell, v);
    check("calls", count, calls);
    check("last cell", count ? ~expected[count-1] : 99, cell);
    check("guarded return", count ? expected[count-1] ^ 2 : v, got);
  }
  return 0;
}
)C";

struct Sample {
  Example Kind;
  unsigned Seed = 0;
};
using Route = std::tuple<Arch, bool, std::string, Sample>;

class SourceRegionProjection : public testing::TestWithParam<Route> {
protected:
  void project(Arch A, bool LLVM, llvm::StringRef Level, Sample Program) {
    const auto [Kind, Seed] = Program;
    Signatures Types(Kind);
    const Chain Steps = Kind == Example::Guards ? guards(Seed) : Chain{};
    auto Image = fixture(A, Types, Steps);
    PipelineOptions Options;
    Options.OnlyFunctionEntries = {Entry};
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    Options.LiftMode = LLVM;
    llvm::LLVMContext Context;
    auto Result = Pipeline().run(Image, Context, Options, &Types);
    ASSERT_TRUE(Result.Success) << Result.Error;
    const auto Audit = llvm::find_if(
        Result.FunctionAudits, [](const auto &F) { return F.Entry == Entry; });
    ASSERT_NE(Audit, Result.FunctionAudits.end());
    ASSERT_EQ(Audit->Disposition, PipelineFunctionDisposition::Accepted)
        << Audit->Diagnostic;
    ASSERT_TRUE(Audit->MedIRVerified);
    ASSERT_TRUE(Audit->DecodeFailures.empty());
    ASSERT_TRUE(Audit->UnsupportedInstructions.empty());
    ASSERT_TRUE(Audit->TruncatedPaths.empty());
    ASSERT_TRUE(Audit->UnprovenReturns.empty());
    RecordProperty("admitted", 1);

    std::string Source;
    llvm::raw_string_ostream Out(Source);
    CEmitterOptions C;
    C.TheArch = A;
    C.Format = Image.Format;
    C.Image = &Image;
    if (LLVM) {
      ASSERT_TRUE(Result.LlvmModule);
      ASSERT_TRUE(Audit->HasLLVMDefinition) << Audit->LLVMDiagnostic;
      ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
      ASSERT_TRUE(
          LLVMCEmitter().emit(*Result.LlvmModule, Out, C, &Types, &Image));
    } else {
      ASSERT_EQ(Result.HighFuncs.size(), 1u);
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, C, &Types));
    }
    // Labels are a valid output, not evidence for or against the result.
    RecordProperty("fallback", int(Source.find("goto ") != std::string::npos));
    ASSERT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    Out << Check;
    if (Kind == Example::Guards)
      guardOracle(Out, Steps);
    else
      Out << (Kind == Example::Calls ? Observer : Swap);
    source_call_execution_test::compileAndRun(
        Source, {Level, "-fkeep-static-consts", "-Werror=uninitialized",
                 "-Werror=incompatible-function-pointer-types",
                 "-fsanitize=undefined", "-fsanitize-trap=all"});
  }
};

// One test per program. A broken seed or writer cannot hide the other rows.
TEST_P(SourceRegionProjection, MatchesOracle) {
  const auto &[A, LLVM, Level, Program] = GetParam();
  RecordProperty("route", LLVM ? "LLVMC" : "HighC");
  RecordProperty("arch", A == Arch::X64 ? "x64" : "AArch64");
  RecordProperty("optimization", Level);
#ifdef NEVERD_TEST_CLANG
  RecordProperty("compiler", NEVERD_TEST_CLANG);
#else
  RecordProperty("compiler", "clang");
#endif
  if (Program.Kind == Example::Guards)
    RecordProperty("seed", Program.Seed);
  RecordProperty("attempted", 1);
  RecordProperty("admitted", 0);
  RecordProperty("fallback", 0);
  project(A, LLVM, Level, Program);
  RecordProperty("checked", int(!HasFailure() && !IsSkipped()));
  RecordProperty("rejected", int(HasFailure()));
  RecordProperty("skipped_count", int(IsSkipped()));
}

std::string projectionName(const testing::TestParamInfo<Route> &Info) {
  const auto &[A, LLVM, Level, Program] = Info.param;
  std::string Name = std::string(A == Arch::X64 ? "X64" : "AArch64") +
                     (LLVM ? "LLVMC" : "HighC") + Level.substr(1);
  if (Program.Kind == Example::Guards)
    return Name + "Guards" + std::to_string(Program.Seed);
  return Name +
         (Program.Kind == Example::Calls ? "OrderedCalls" : "ParallelSwap");
}

INSTANTIATE_TEST_SUITE_P(
    C11, SourceRegionProjection,
    testing::Combine(testing::Values(Arch::X64, Arch::AArch64), testing::Bool(),
                     testing::Values(std::string("-O0"), std::string("-O2")),
                     testing::Values(Sample{Example::Swap},
                                     Sample{Example::Calls},
                                     Sample{Example::Guards, 3326},
                                     Sample{Example::Guards, 3327},
                                     Sample{Example::Guards, 3328},
                                     Sample{Example::Guards, 3329})),
    projectionName);
} // namespace
