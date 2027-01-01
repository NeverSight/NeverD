//===- AAPCS64CallContractTests.cpp - AArch64 call arguments -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// AArch64 code reaches another module's routine through the pointer it loads
// from the slot the loader binds to that routine: a PLT entry's `adrp x16;
// ldr x17, [x16, #slot]; add x16, x16, #slot; br x17`, or a call built with
// -fno-plt.  The routine's prototype gives the arguments it takes, which a
// function passing its own on takes as its parameters.
//
//===----------------------------------------------------------------------===//

#include "../../../lib/backend/c/VariadicImportStub.h"
#include "../../../lib/pipeline/PipelineLowIRDetail.h"
#include "SourceCallExecution.h"
#include "WindowsMixedScalarFixture.h"
#include "WindowsVariadicFixture.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/c/render/AArch64/AArch64ResultStorageC.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/BinaryFormat/MachO.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/Regex.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {
#define AAPCS64_CALL_VALUE(Type, Name, Value)                                  \
  inline constexpr Type Name = Value;
#define AAPCS64_CALL_TEXT(Name, Text) inline constexpr char Name[] = Text;
#include "AAPCS64CallContractFixtures.def"

using namespace neverd;

constexpr va_t Text = 0x10000;
constexpr va_t Plt = 0x10100;
constexpr va_t Got = 0x20000;

uint32_t adrp(unsigned Rd, va_t At, va_t Target) {
  const uint32_t Pages =
      static_cast<uint32_t>((Target >> 12) - (At >> 12)) & 0x1FFFFF;
  return 0x90000000u | (Pages & 3) << 29 | (Pages >> 2) << 5 | Rd;
}
uint32_t ldrX(unsigned Rt, unsigned Rn, va_t Slot) {
  return 0xF9400000u | static_cast<uint32_t>(Slot & 0xFFF) / 8 << 10 | Rn << 5 |
         Rt;
}
uint32_t addX(unsigned Rd, unsigned Rn, va_t Slot) {
  return 0x91000000u | static_cast<uint32_t>(Slot & 0xFFF) << 10 | Rn << 5 | Rd;
}
uint32_t br(unsigned Rn) { return 0xD61F0000u | Rn << 5; }
uint32_t blr(unsigned Rn) { return 0xD63F0000u | Rn << 5; }
constexpr uint32_t PushFrame = 0xA9BF7BFDu; // stp x29, x30, [sp, #-16]!
constexpr uint32_t SetFrame = 0x910003FDu;  // mov x29, sp
constexpr uint32_t AddW0One = 0x11000400u;  // add w0, w0, #1
constexpr uint32_t PopFrame = 0xA8C17BFDu;  // ldp x29, x30, [sp], #16
constexpr uint32_t Ret = 0xD65F03C0u;
/// The support routine that hands a callee result storage in X8, which
/// assembles to nothing where the C is built for another target.
constexpr const char *kResultStorageRoutine =
    NEVERD_C_SUPPORT_DIR "/neverd_abi_aarch64.S";
/// The driver of the routed call tests: take_pair, and on AArch64 the
/// routine itself handing a native callee storage and seven or eight words,
/// the last one or two of which it reads from the stack.
constexpr const char *kRoutineOfEightArguments = R"C(
#if defined(__aarch64__)
struct eight_sums { uint64_t low, high, unused; };
static struct eight_sums sum_eight(uint64_t a, uint64_t b, uint64_t c,
                                   uint64_t d, uint64_t e, uint64_t f,
                                   uint64_t g, uint64_t h) {
  struct eight_sums sums = {a + b + c + d, e + f + g + h, 0};
  return sums;
}
static struct eight_sums sum_seven(uint64_t a, uint64_t b, uint64_t c,
                                   uint64_t d, uint64_t e, uint64_t f,
                                   uint64_t g) {
  return sum_eight(a, b, c, d, e, f, g, 0);
}
#endif
int main(void) {
  if (take_pair() != 15)
    return 1;
#if defined(__aarch64__)
  struct eight_sums sums = {0, 0, 0};
  ((void (*)(void *, void *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
             uint64_t, uint64_t, uint64_t))neverd_aarch64_call_with_result)(
      (void *)sum_eight, &sums, 1, 2, 3, 4, 5, 6, 7, 8);
  if (sums.low != 10 || sums.high != 26)
    return 2;
  ((void (*)(void *, void *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
             uint64_t, uint64_t))neverd_aarch64_call_with_result_one_slot)(
      (void *)sum_seven, &sums, 8, 7, 6, 5, 4, 3, 2);
  if (sums.low != 26 || sums.high != 9)
    return 3;
#endif
  return 0;
}
)C";
/// write_float_buffer as native code, which takes its buffer in X8.
constexpr const char *kNativeFloatBufferWriter = R"C(
__attribute__((naked)) uint64_t write_float_buffer(uint64_t value, float input,
                                                   void *buffer) {
  __asm__ volatile("str x0, [x8]\n\tfcvtzs w1, s0\n\tstr w1, [x8, #8]\n\tret");
}
)C";

/// The canonical PLT entry at \p At for the import in \p Slot.
std::vector<uint32_t> pltEntry(va_t At, va_t Slot) {
  return {adrp(16, At, Slot), ldrX(17, 16, Slot), addX(16, 16, Slot), br(17)};
}

void place(Segment &Seg, va_t At, const std::vector<uint32_t> &Words) {
  for (size_t I = 0; I < Words.size(); ++I)
    for (unsigned B = 0; B < 4; ++B)
      Seg.Data[At - Seg.VA + I * 4 + B] =
          static_cast<uint8_t>(Words[I] >> (8 * B));
}

Segment codeSegment(const char *Name, va_t VA, size_t Size) {
  Segment Seg;
  Seg.Name = Name;
  Seg.VA = VA;
  Seg.Size = Seg.FileSz = Size;
  Seg.Data.assign(Size, 0);
  Seg.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  return Seg;
}

/// An AArch64 ELF image with \p Code placed at its addresses, the function
/// symbols \p Functions, and \p Imports bound to consecutive GOT slots from
/// Got.  The loader binds the slot of a symbol no module of the image
/// defines; one the image defines (\p Defined) it relocates to the image's
/// own routine.  The PLT entries pair with their imports as the loader pairs
/// them.
BinaryImage
makeImage(const std::vector<std::pair<va_t, std::vector<uint32_t>>> &Code,
          const std::vector<std::pair<va_t, const char *>> &Functions,
          const std::vector<const char *> &Imports, bool Defined = false,
          BinaryFormat Format = BinaryFormat::ELF) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = Format;
  Segment TextSeg = codeSegment(".text", Text, Plt - Text);
  Segment PltSeg = codeSegment(".plt", Plt, 0x100);
  for (const auto &[At, Words] : Code)
    place(At < Plt ? TextSeg : PltSeg, At, Words);
  Img.Segments.push_back(std::move(TextSeg));
  Img.Segments.push_back(std::move(PltSeg));
  Segment GotSeg;
  GotSeg.Name = ".got";
  GotSeg.VA = Got;
  GotSeg.Size = GotSeg.FileSz = 8 * Imports.size();
  GotSeg.Data.assign(GotSeg.Size, 0);
  GotSeg.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Img.Segments.push_back(std::move(GotSeg));
  for (size_t I = 0; I < Imports.size(); ++I) {
    Img.Imports.push_back({"libc.so", Imports[I], 0, Got + 8 * I});
    if (!Defined)
      EXPECT_TRUE(Img.recordImportStorageSlot(
          Got + 8 * I, Imports[I], 0, ImportStorageEvidence::LoaderBind));
  }
  for (const auto &[Entry, Name] : Functions) {
    Symbol Function = Symbol::makeFunc(Entry);
    Function.Name = Name;
    Img.Symbols.push_back(std::move(Function));
  }
  scanImportThunks(Img);
  pairVariadicImportJumps(Img);
  return Img;
}

PipelineResult run(const BinaryImage &Img, llvm::LLVMContext &Ctx,
                   std::set<va_t> Entries, bool LLVM = false) {
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = std::move(Entries);
  Opts.LiftMode = LLVM;
  return Pipeline().run(Img, Ctx, Opts);
}

/// HighC for the functions at \p Entries of \p Img.
std::string highC(const BinaryImage &Img, std::set<va_t> Entries) {
  llvm::LLVMContext Ctx;
  const PipelineResult Result = run(Img, Ctx, std::move(Entries));
  EXPECT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  return Source;
}

/// The text of function \p Name's definition, its signature included.
std::string body(const std::string &Source, const std::string &Name) {
  const size_t At = Source.find(" " + Name + "(");
  if (At == std::string::npos)
    return {};
  const size_t Open = Source.find('{', At);
  const size_t Close = Source.find("\n}", Open);
  if (Open == std::string::npos || Close == std::string::npos)
    return {};
  const size_t Begin = Source.rfind('\n', At) + 1;
  return Source.substr(Begin, Close + 2 - Begin);
}

TEST(AAPCS64CallContract, SelectedWindowsCallsRegisterOnlyCertifiedVeneers) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  constexpr va_t Uncalled = Plt + 0x10;
  constexpr va_t WrongSlot = Plt + 0x20;
  constexpr va_t InsideFunction = Plt + 0x30;
  Segment Code = codeSegment(".text", Text, 0x200);
  const auto Call = [](va_t From, va_t To) {
    return 0x94000000u | static_cast<uint32_t>((To - From) / sizeof(uint32_t));
  };
  place(Code, Text,
        {PushFrame, Call(Text + 4, Plt), Call(Text + 8, WrongSlot),
         Call(Text + 12, InsideFunction), PopFrame, Ret});
  for (va_t At : {Plt, Uncalled, WrongSlot, InsideFunction}) {
    const va_t Slot = At == WrongSlot ? Got + 8 : Got;
    place(Code, At, {adrp(16, At, Slot), ldrX(16, 16, Slot), br(16)});
  }
  Img.Segments.push_back(std::move(Code));
  Img.Imports.push_back({"IPHLPAPI.dll", "IcmpCloseHandle", 0, Got});
  Img.KnownCodeRanges.emplace_back(InsideFunction - 4, InsideFunction + 12);
  Img.LoadOnlyFunctionEntries.insert(Text);
  for (bool HasSymbolSize : {false, true}) {
    BinaryImage Selected = Img;
    if (HasSymbolSize)
      Selected.Symbols.push_back(Symbol::makeFunc(Text, 24));
    runPostLoadDiscovery(Selected, "test");
    EXPECT_EQ(Selected.findImportStubAt(Plt), &Selected.Imports.front());
    EXPECT_EQ(Selected.findImportStubAt(Uncalled), nullptr);
    EXPECT_EQ(Selected.findImportStubAt(WrongSlot), nullptr);
    EXPECT_EQ(Selected.findImportStubAt(InsideFunction), nullptr);
  }
}

TEST(AAPCS64CallContract, WholeWindowsSourceLeavesImportVeneersToTheLinker) {
  BinaryImage Img;
  Img.Format = BinaryFormat::COFF;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Segments.push_back(codeSegment(".text", Text, 0x200));
  Img.Imports.push_back({"IPHLPAPI.dll", "IcmpCloseHandle", 0, Got});
  ASSERT_TRUE(Img.recordImportStub(Plt, 0));
  HighFunc Caller, Veneer;
  Caller.Name = "caller";
  Caller.Entry = Text;
  Veneer.Name = "sub_10100";
  Veneer.Entry = Plt;
  CEmitterOptions Opts;
  Opts.Format = Img.Format;
  Opts.TheArch = Img.Arch;
  Opts.Image = &Img;
  Opts.WholeProgram = true;
  const auto Source = [&](const std::vector<HighFunc> &Functions) {
    std::string Result;
    llvm::raw_string_ostream Out(Result);
    EXPECT_TRUE(HighCEmitter().emit(Functions, Out, Opts));
    return Result;
  };
  const std::string Mark = "neverd.entry: 0x10100";
  EXPECT_EQ(Source({Caller, Veneer}).find(Mark), std::string::npos);
  EXPECT_NE(Source({Veneer}).find(Mark), std::string::npos);

  Img.Exports.push_back({"", 17, Plt});
  EXPECT_NE(Source({Caller, Veneer}).find(Mark), std::string::npos);
}

TEST(AAPCS64CallContract, FloatingCallResultsSurviveViewsAndSharedReturns) {
  for (bool Double : {false, true})
    for (bool IntegerResult : {false, true}) {
      SCOPED_TRACE(Double);
      SCOPED_TRACE(IntegerResult);
      const uint32_t MoveToOne = Double ? 0x1E604001 : 0x1E204001;
      const uint32_t MoveToZero = Double ? 0x1E604020 : 0x1E204020;
      std::vector<uint32_t> Code{
          0xA9BE7BFD, // stp x29,x30,[sp,-32]!
          0xF9000BF3, // str x19,[sp,16]
          SetFrame,
          0xAA0103F3, // mov x19,x1
          0xB4000140, // cbz x0,zero
          0xAA1F03E1, // mov x1,xzr
          0,          // bl strtof/strtod
          0xB4000113, // cbz x19,done
          0x2F00E401, // movi d1,0
          0xF1000A7F, // cmp x19,2
          0x54000041, // b.ne selected
          MoveToOne,  // fmov s1,s0 / d1,d0
          MoveToZero, // selected: fmov s0,s1 / d0,d1
          0x14000002, // b done
          0x2F00E400, // zero: movi d0,0
      };
      Code[6] = 0x94000000 | ((Plt - (Text + 6 * 4)) / 4);
      if (IntegerResult)
        Code.push_back(0xD28000E0); // done: mov x0,7
      Code.insert(Code.end(), {0xF9400BF3, 0xA8C27BFD, Ret});
      const auto Image = makeImage({{Text, Code}, {Plt, pltEntry(Plt, Got)}},
                                   {{Text, "conditional_parse"}},
                                   {Double ? "strtod" : "strtof"});
      for (bool LLVM : {false, true}) {
        llvm::LLVMContext Context;
        auto Result = run(Image, Context, {Text}, LLVM);
        ASSERT_TRUE(Result.Success) << Result.Error;
        std::string Source;
        llvm::raw_string_ostream Output(Source);
        CEmitterOptions Options;
        Options.TheArch = Image.Arch;
        Options.Format = Image.Format;
        Options.Image = &Image;
        ASSERT_TRUE(
            LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, Options,
                                       nullptr, &Image)
                 : HighCEmitter().emit(Result.HighFuncs, Output, Options));
        EXPECT_EQ(Source.find("unknown value"), std::string::npos) << Source;
        EXPECT_NE(Source.find(IntegerResult ? "int64_t conditional_parse"
                              : Double      ? "double conditional_parse"
                                            : "float conditional_parse"),
                  std::string::npos)
            << Source;
        const std::string Oracle = IntegerResult ? R"oracle(
int main(void) {
  return conditional_parse((uintptr_t)"-3.25", 0) != 7 ||
         conditional_parse((uintptr_t)"-3.25", 1) != 7 ||
         conditional_parse((uintptr_t)"-3.25", 2) != 7 ||
         conditional_parse(0, 0) != 7;
}
)oracle"
                                                 : R"oracle(
int main(void) {
  return conditional_parse((uintptr_t)"-3.25", 0) != -3.25 ||
         conditional_parse((uintptr_t)"-3.25", 1) != 0 ||
         conditional_parse((uintptr_t)"-3.25", 2) != -3.25 ||
         conditional_parse(0, 0) != 0;
}
)oracle";
        source_call_execution_test::compileAndRun(Source + Oracle);
      }
    }
}

TEST(AAPCS64CallContract, SelectedCallsKeepBothProvenReturnWords) {
  constexpr va_t Callee = Text + 0x40;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 8)) / 4);
  // Return {x + 7, x * 8}. The caller consumes both words before any write.
  BinaryImage Image = makeImage(
      {{Text, {PushFrame, SetFrame, Call, 0xCA010000u, PopFrame, Ret}},
       {Callee, {0xD37DF001u, 0x91001C00u, Ret}}},
      {{Text, "pair_caller"}, {Callee, "omitted_pair"}}, {});
  for (BinaryFormat Format :
       {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF}) {
    Image.Format = Format;
    PipelineAnalysisCache Cache;
    std::string Cold;
    for (const auto &Entries :
         {std::set<va_t>{Text}, std::set<va_t>{Text, Callee},
          std::set<va_t>{Text}}) {
      SCOPED_TRACE(static_cast<int>(Format));
      SCOPED_TRACE(Entries.size());
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = Entries;
      Options.AnalysisCache = &Cache;
      const auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.HighFuncs.size(), Entries.size());
      const auto Caller =
          std::find_if(Result.MedFuncs.begin(), Result.MedFuncs.end(),
                       [](const MedFunc &F) { return F.Entry == Text; });
      ASSERT_NE(Caller, Result.MedFuncs.end());
      bool Pair = false;
      for (const auto &Block : Caller->Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL && Op.NumInputs &&
              Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal == Callee)
            Pair = Op.Output.Kind == MedVar::Temp && Op.Output.Size == 16;
      EXPECT_TRUE(Pair);
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, COptions));
      EXPECT_EQ(Source.find("unknown value"), std::string::npos) << Source;
      EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
      if (Entries.size() == 1) {
        if (Cold.empty())
          Cold = Source;
        else
          EXPECT_EQ(Source, Cold);
        // Compile the selected source against the independently specified
        // callee too: a scalar extern declaration would truncate x1 again.
        Source += R"C(
unsigned __int128 omitted_pair(uint64_t x) {
  return (unsigned __int128)(x << 3) << 64 | (uint64_t)(x + 7);
}

)C";
      }
      source_call_execution_test::compileAndRun(Source + R"C(
int main(void) {
  uint64_t values[] = {0, 1, 7, 0xFFFFFFFF, 0x123456789ABCDEF0,
                       0xFFFFFFFFFFFFFFFF};
  for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); ++i)
    if ((uint64_t)pair_caller(values[i]) !=
        ((values[i] + 7) ^ (values[i] << 3)))
      return 1;
  return 0;
}
)C");
    }
  }
}

TEST(AAPCS64CallContract, ScalarTailOfARegisterPairTakesOnlyItsFirstWord) {
  // Both wrappers forward x0 and x1, and supply x2. Only one wrapper's
  // callers prove a second result; that still proves the pair for make_words.
  constexpr va_t Use = Text + 0x20, Both = Text + 0x40, Make = Text + 0x60;
  const auto Tail = [](va_t From) {
    return uint32_t(0x14000000 | ((Make - (From + 4)) / 4));
  };
  const uint32_t Call = 0x94000000 | ((Both - (Use + 8)) / 4);
  const auto Image = makeImage(
      {{Text, {0x52800142, Tail(Text)}}, // mov w2,10; b make_words
       {Use, {PushFrame, SetFrame, Call, 0xCA010000, PopFrame, Ret}},
       {Both, {0x528002E2, Tail(Both)}},       // mov w2,23; b make_words
       {Make, {0x8B020000, 0xCA020021, Ret}}}, // add x0,x0,x2; eor x1,x1,x2
      {{Text, "one_word"},
       {Use, "consume_words"},
       {Both, "two_words"},
       {Make, "make_words"}},
      {});
  for (bool IncludeMaker : {false, true})
    for (auto [LLVM, NoOpt] :
         {std::pair{false, false}, {true, false}, {true, true}}) {
      SCOPED_TRACE(IncludeMaker);
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(NoOpt);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text, Use, Both};
      if (IncludeMaker)
        Options.OnlyFunctionEntries.insert(Make);
      Options.SourceProjection = true;
      Options.LiftMode = LLVM;
      Options.NoOpt = NoOpt;
      auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      const auto One = llvm::find_if(
          Result.MedFuncs, [](const MedFunc &F) { return F.Entry == Text; });
      ASSERT_NE(One, Result.MedFuncs.end());
      EXPECT_TRUE(One->MultiReturn.empty());
      bool TookPair = false;
      for (const auto &Block : One->Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL)
            TookPair = Op.Output.Kind == MedVar::Temp && Op.Output.Size == 16;
      EXPECT_TRUE(TookPair);
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      ASSERT_TRUE(
          LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                     nullptr, &Image)
               : HighCEmitter().emit(Result.HighFuncs, Output, COptions));
      if (!IncludeMaker)
        Source += R"C(
typedef __typeof__(make_words(0, 0, 0)) words;
words make_words(uint64_t x, uint64_t y, uint64_t z) {
  unsigned __int128 pair = ((unsigned __int128)(y ^ z) << 64) | (x + z);
  return __builtin_bit_cast(words, pair);
}
)C";
      source_call_execution_test::compileAndRun(Source + R"C(
int main(void) {
  uint64_t xs[] = {0, 7, 0x8123456789ABCDEF, UINT64_MAX};
  for (unsigned i = 0; i < sizeof(xs) / sizeof(xs[0]); ++i) {
    uint64_t x = xs[i], y = x ^ 0xF2123456789ABCDE;
    if ((uint64_t)one_word(x, y) != x + 10 ||
        (uint64_t)consume_words(x, y) != ((x + 23) ^ (y ^ 23)))
      return 1;
  }
  return 0;
}
)C",
                                                {"-Werror=fortify-source"});
    }
}

TEST(AAPCS64CallContract, RustTagRefinementRetainsItsConditionalPayload) {
  // refine maps {tag, data} to {1, 37} only for an untagged zero byte.
  // flag drops the payload. Its tail branch alone cannot prove a pair.
  constexpr va_t Make = Text + 0x40, Flag = Text + 0x60;
  const auto Image = makeImage(
      {{Text,
        {PushFrame, SetFrame, 0x52800222, // mov w2,17
         0x9400000D,                      // bl make
         0x72001C3F,                      // tst w1,#255
         0x528004AC,                      // mov w12,37
         0x1A9F17ED,                      // cset w13,eq
         0x6A2001BF,                      // bics wzr,w13,w0
         0x1A811181,                      // csel w1,w12,w1,ne
         0x2A0D000C,                      // orr w12,w0,w13
         0x12000180,                      // and w0,w12,#1
         PopFrame, Ret}},
       {Make, {0x12000000, 0x4A020021, Ret}}, // and w0,w0,1; eor w1,w1,w2
       {Flag, {0x52800222, 0x17FFFFF7}}},     // mov w2,17; b make
      {{Text, "_RNvC4demo6refine"},
       {Make, "_RNvC4demo4make"},
       {Flag, "_RNvC4demo4flag"}},
      {});
  // HighC must not upgrade ambiguous scratch writes from the body alone.
  const auto ExpectScalar = [&](const BinaryImage &Input) {
    llvm::LLVMContext Context;
    const auto Result = run(Input, Context, {Text, Make});
    ASSERT_TRUE(Result.Success) << Result.Error;
    const auto F = llvm::find_if(
        Result.MedFuncs, [](const MedFunc &MF) { return MF.Entry == Text; });
    ASSERT_NE(F, Result.MedFuncs.end());
    EXPECT_TRUE(F->MultiReturn.empty());
  };
  auto DifferentCondition = Image;
  // ands instead of bics: replace the payload on the *opposite* incoming
  // tag. Each expression still has both dependencies, but they disagree.
  place(DifferentCondition.Segments.front(), Text + 7 * 4, {0x6A0001BF});
  ExpectScalar(DifferentCondition);
  auto Untyped = Image;
  Untyped.Symbols.front().Name = "ordinary_filter";
  ExpectScalar(Untyped);
  auto Address = Image;
  // A code address from ADR or a page fragment from ADRP is not a numeric
  // replacement, even if its linked bits happen to fit a scalar.
  place(Address.Segments.front(), Text + 4 * 4, {0xF2401C3F}); // tst x1,#255
  place(Address.Segments.front(), Text + 8 * 4,
        {0x9A811181}); // csel x1,x12,x1,ne
  place(Address.Segments.front(), Text + 5 * 4, {0x1000016C}); // adr x12,make
  ExpectScalar(Address);
  place(Address.Segments.front(), Text + 5 * 4, {0x9000000C}); // adrp x12,make
  ExpectScalar(Address);
  auto Narrow = Image;
  // A test on 40 bits of X1 followed by a select on W1 does not pass
  // through the tested payload on the unmodified path.
  place(Narrow.Segments.front(), Text + 4 * 4, {0xF2409C3F});
  ExpectScalar(Narrow);
  auto Spill = Image;
  place(Spill.Segments.front(), Text, {0xA9BE7BFD}); // reserve 32 bytes
  place(Spill.Segments.front(), Text + 11 * 4,
        {0xB90013E1, 0xA8C27BFD, Ret}); // str w1,[sp,16]; pop; ret
  ExpectScalar(Spill);
  for (bool IncludeMaker : {true, false})
    for (auto [LLVM, NoOpt] :
         {std::pair{false, false}, {true, false}, {true, true}}) {
      SCOPED_TRACE(IncludeMaker);
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(NoOpt);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text, Flag};
      if (IncludeMaker)
        Options.OnlyFunctionEntries.insert(Make);
      Options.SourceProjection = true;
      Options.LiftMode = LLVM;
      Options.NoOpt = NoOpt;
      auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      for (const auto &F : Result.MedFuncs)
        EXPECT_EQ(F.MultiReturn.size(), F.Entry == Flag ? 0u : 2u) << F.Name;
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      ASSERT_TRUE(
          LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                     nullptr, &Image)
               : HighCEmitter().emit(Result.HighFuncs, Output, COptions));
      if (!IncludeMaker)
        Source += R"C(
typedef __typeof__(demo_make(0, 0, 0)) words;
words demo_make(uint64_t x, uint64_t y, uint64_t z) {
  unsigned __int128 pair = ((unsigned __int128)(uint32_t)(y ^ z) << 64) | (x & 1);
  return __builtin_bit_cast(words, pair);
}
)C";
      source_call_execution_test::compileAndRun(Source + R"C(
int main(void) {
  uint32_t data[] = {0, 1, 37, 255, 256, UINT32_MAX};
  for (unsigned i = 0; i < sizeof(data) / sizeof(data[0]); ++i)
    for (unsigned tag = 0; tag < 2; ++tag) {
      uint32_t y = data[i] ^ 17;
      unsigned __int128 v = __builtin_bit_cast(unsigned __int128, demo_refine(tag, y));
      int change = !tag && !(uint8_t)data[i];
      if ((uint64_t)v != (tag || change) || (v >> 64) != (change ? 37 : data[i]) ||
          demo_flag(tag, y) != tag)
        return 1;
    }
  return 0;
}
)C");
    }
}

TEST(AAPCS64CallContract, RustTagAndPayloadReachOneSharedReturn) {
  // In assemble both results are moved to the ABI registers after the
  // join. In select X1 itself is joined; its untouched edge is known zero.
  constexpr va_t Select = Text + 0x40;
  const std::vector<uint32_t> SelectBody{0xB40000E1, // cbz x1,empty
                                         0x72001C1F, // tst w0,#255
                                         0x528004AC, // mov w12,37
                                         0x52800008, // mov w8,0
                                         0x1A9F17E9, // cset w9,eq
                                         0x1A800181, // csel w1,w12,w0,eq
                                         0x14000004, // b pair
                                         0x72001C3F, // empty: tst w1,#255
                                         0x52800028, // mov w8,1
                                         0x1A9F17E9, // cset w9,eq
                                         0x2A080120, // pair: orr w0,w9,w8
                                         Ret};
  const auto Image = makeImage(
      {{Text,
        {0xB40000C0, // cbz x0,miss
         0x72001C3F, // tst w1,#255
         0x528004AC, // mov w12,37
         0x1A9F17ED, // cset w13,eq
         0x1A81018E, // csel w14,w12,w1,eq
         0x14000003, // b pair
         0x5280002D, // miss: mov w13,1
         0x5280012E, // mov w14,9
         0x120001A0, // pair: and w0,w13,1
         0x2A0E03E1, // mov w1,w14
         Ret}},
       {Select, SelectBody}},
      {{Text, "_RNvC4demo8assemble"}, {Select, "_RNvC4demo6select"}}, {});
  // Changing one operand must not let the join itself become evidence.
  const auto ExpectShape = [&](va_t Entry, unsigned Index,
                               const std::vector<uint32_t> &Words,
                               unsigned Fields = 0) {
    SCOPED_TRACE(Index);
    SCOPED_TRACE(Words.front());
    auto Variant = Image;
    place(Variant.Segments.front(), Entry + 4 * Index, Words);
    llvm::LLVMContext Context;
    const auto Result = run(Variant, Context, {Entry});
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    EXPECT_EQ(Result.MedFuncs.front().MultiReturn.size(), Fields);
  };
  ExpectShape(Text, 3, {0x1A9F07ED}); // cset w13,ne: payload predicate differs
  ExpectShape(Text, 6, {0x5280000D}); // no alternate tag
  ExpectShape(Select, 0, {0xB40000E0});       // cbz x0: X1 not known zero
  ExpectShape(Select, 1, {0x72001C5F});       // test w2, not the payload
  ExpectShape(Select, 9, {0x52800049});       // mov w9,2: not a Boolean
  ExpectShape(Select, 11, {0xB9000041, Ret}); // consume w1 via str w1,[x2]
  const auto CheckPrefix = [&](std::vector<uint32_t> Prefix, unsigned Fields) {
    Prefix.insert(Prefix.end(), SelectBody.begin() + 1, SelectBody.end());
    ExpectShape(Select, 0, Prefix, Fields);
  };
  // An edge reaching empty with a new W1 is valid. Neither a second edge
  // carrying the unchanged X1 nor a nested PHI forwarding it is valid.
  CheckPrefix({0xB4000141, 0xB5000062, 0x52800021, 0x14000007}, 2);
  CheckPrefix({0xB4000161, 0xB4000140, 0xB5000062, 0x52800021, 0x14000007}, 0);
  CheckPrefix(
      {0xB4000181, 0xB50000A2, 0xB4000040, 0x52800021, 0xB9000040, 0x14000007},
      0);
  // Constant folding can reveal several unrelated selects on the other
  // arm. They do not compete with the single coupled predicate and payload.
  CheckPrefix({0xB4000201, 0xB5000122, 0x71000C3F, 0x1A9F87E9, 0x52800028,
               0x5280012C, 0x1A8C3021, 0x71001C3F, 0x1A818181, 0x1400000A},
              2);
  for (auto [LLVM, NoOpt] :
       {std::pair{false, false}, {true, false}, {true, true}}) {
    SCOPED_TRACE(LLVM);
    SCOPED_TRACE(NoOpt);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text, Select};
    Options.SourceProjection = true;
    Options.LiftMode = LLVM;
    Options.NoOpt = NoOpt;
    auto Result = Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    for (const auto &F : Result.MedFuncs)
      EXPECT_EQ(F.MultiReturn.size(), 2u) << F.Name;
    std::string Source;
    llvm::raw_string_ostream Output(Source);
    CEmitterOptions COptions;
    COptions.TheArch = Image.Arch;
    COptions.Format = Image.Format;
    COptions.Image = &Image;
    ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                           nullptr, &Image)
                     : HighCEmitter().emit(Result.HighFuncs, Output, COptions));
    source_call_execution_test::compileAndRun(Source + R"C(
int main(void) {
  uint32_t data[] = {0, 1, 37, 255, 256, UINT32_MAX};
  for (unsigned i = 0; i < sizeof(data) / sizeof(data[0]); ++i)
    for (unsigned present = 0; present < 2; ++present) {
      uint32_t v = data[i], updated = (uint8_t)v ? v : 37;
      unsigned tag = !present || !(uint8_t)v;
      unsigned __int128 first =
        __builtin_bit_cast(unsigned __int128, demo_assemble(present, v));
      unsigned __int128 second =
        __builtin_bit_cast(unsigned __int128, demo_select(v, present));
      if ((uint64_t)first != tag || (first >> 64) != (present ? updated : 9) ||
          (uint64_t)second != tag || (second >> 64) != (present ? updated : 0))
        return 1;
    }
  return 0;
}
)C");
  }
}

TEST(AAPCS64CallContract, AnOutlineAtomicReturnsOneWordAcrossItsKeptX1) {
  // __aarch64_ldadd8_rel returns the old value in X0 and keeps X1, where the
  // caller still holds the pointer it passed: the next call that takes X0
  // and X1 takes the caller's own X1, not a second word of the helper's
  // result, whose X1 the helper never writes.
  constexpr va_t Helper = Text + 0x40, Taker = Text + 0x60;
  const auto bl = [](va_t At, va_t Target) {
    return 0x94000000u | (((Target - At) / 4) & 0x03FFFFFFu);
  };
  const BinaryImage Image =
      makeImage({{Text,
                  {PushFrame, SetFrame,
                   0xAA0003E1u, // mov x1, x0
                   0x92800000u, // mov x0, #-1
                   bl(Text + 16, Helper), bl(Text + 20, Taker), PopFrame, Ret}},
                 {Helper, {0xF8600020u, Ret}}, // ldaddl x0, x0, [x1]
                 {Taker, {0xF9000020u, Ret}}}, // str x0, [x1]
                {{Text, "release_one"},
                 {Helper, "__aarch64_ldadd8_rel"},
                 {Taker, "consume"}},
                {});
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  const auto Result = Pipeline().run(Image, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  const auto Med =
      std::find_if(Result.MedFuncs.begin(), Result.MedFuncs.end(),
                   [&](const MedFunc &F) { return F.Entry == Helper; });
  ASSERT_NE(Med, Result.MedFuncs.end());
  EXPECT_TRUE(Med->MultiReturn.empty());
  const auto High =
      std::find_if(Result.HighFuncs.begin(), Result.HighFuncs.end(),
                   [&](const HighFunc &F) { return F.Entry == Helper; });
  ASSERT_NE(High, Result.HighFuncs.end());
  ASSERT_TRUE(High->ReturnType);
  EXPECT_EQ(High->ReturnType->Size, 8u);
}

TEST(AAPCS64CallContract, AWordTakenInPlaceKeepsBothProvenReturnWords) {
  // pair_caller passes what omitted_pair returns straight on to the next
  // call, as `resume_unwind(catch_unwind::cleanup(p))` does: no instruction
  // reads X1, but the next callee takes it, so the call keeps both proven
  // words, where the selection leaves the callee out and where it holds it.
  // The taker is an ordinary routine, or one the name list says never
  // returns (rust_panic), whose summary still gives the words its own
  // callee reads.
  constexpr va_t Callee = Text + 0x40, Taker = Text + 0x60, Sink = Text + 0x80;
  const auto bl = [](va_t At, va_t Target) {
    return 0x94000000u | (((Target - At) / 4) & 0x03FFFFFFu);
  };
  for (const bool NoReturn : {false, true}) {
    SCOPED_TRACE(NoReturn);
    BinaryImage Image = makeImage(
        {{Text,
          {PushFrame, SetFrame, bl(Text + 8, Callee), bl(Text + 12, Taker),
           PopFrame, Ret}},
         // {x + 7, x << 3}
         {Callee, {0xD37DF001u, 0x91001C00u, Ret}},
         {Taker, NoReturn ? std::vector<uint32_t>{PushFrame, SetFrame,
                                                  bl(Taker + 8, Sink),
                                                  0xD4200020u} // brk #1
                          : std::vector<uint32_t>{0xCA010000u, Ret}},
         {Sink, {0xCA010000u, Ret}}}, // eor x0, x0, x1
        {{Text, "pair_caller"},
         {Callee, "omitted_pair"},
         {Taker, NoReturn ? "rust_panic" : "combine"},
         {Sink, "sink"}},
        {});
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
      for (const std::set<va_t> &Selection :
           {std::set<va_t>{Text}, std::set<va_t>{Text, Callee, Taker, Sink}}) {
        SCOPED_TRACE(static_cast<int>(Format));
        SCOPED_TRACE(Selection.size());
        Image.Format = Format;
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = Selection;
        const auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        const auto Caller =
            std::find_if(Result.MedFuncs.begin(), Result.MedFuncs.end(),
                         [](const MedFunc &F) { return F.Entry == Text; });
        ASSERT_NE(Caller, Result.MedFuncs.end());
        bool Pair = false;
        for (const auto &Block : Caller->Blocks)
          for (const auto &Op : Block.Ops)
            if (Op.Opcode == NdOp::CALL && Op.NumInputs &&
                Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal == Callee)
              Pair = Op.Output.Kind == MedVar::Temp && Op.Output.Size == 16;
        EXPECT_TRUE(Pair);
        const auto Definition =
            std::find_if(Result.MedFuncs.begin(), Result.MedFuncs.end(),
                         [&](const MedFunc &F) { return F.Entry == Callee; });
        if (Definition != Result.MedFuncs.end())
          EXPECT_EQ(Definition->MultiReturn.size(), 2u);
      }
  }
}

TEST(AAPCS64CallContract, WindowsBoundSourceDefinitionsKeepDeclaredRegisters) {
  class Bound final : public NullDebugContext {
  public:
    llvm::ArrayRef<va_t> boundFunctionEntries() const override {
      static constexpr va_t Entries[] = {Text, Plt};
      return Entries;
    }
    std::optional<FunctionSym> resolveFunction(va_t Entry) const override {
      if (Entry != Text && Entry != Plt)
        return std::nullopt;
      FunctionSym S;
      S.Name = Entry == Text ? "setup" : "unload";
      S.Addr = Entry;
      S.PlatformConvention = S.ExplicitEntryDeclaration = true;
      S.ReturnType = NdType::makeInt(4, true);
      if (Entry == Text)
        S.Params.emplace_back("context", NdType::makePtr(NdType::makeVoid()));
      return S;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  const va_t Helper = Plt + 0x20;
  BinaryImage Image = makeImage(
      {{Text, {0x528000E0u, Ret}}, // mov w0, #7
       {Plt, {PushFrame, SetFrame, 0x94000006u, PopFrame, Ret}},
       {Helper, {0x91000400u, Ret}}}, // add x0, x0, #1
      {{Text, "setup"}, {Plt, "unload"}, {Helper, "consume_word"}}, {});
  Image.Format = BinaryFormat::COFF;
  for (auto [LLVM, Source] : {std::pair{false, true}, std::pair{true, true},
                              std::pair{true, false}}) {
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.LiftMode = LLVM;
    Options.SourceProjection = LLVM && Source;
    Options.OnlyFunctionEntries = {Text, Plt, Helper};
    const auto Result = Pipeline().run(Image, Context, Options, &Debug);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 3u);
    for (const auto &Function : Result.MedFuncs) {
      if (Function.Entry == Helper) {
        EXPECT_FALSE(Function.ExactRegisterParameters);
        EXPECT_EQ(Function.Params.size(), 1u);
      } else {
        EXPECT_EQ(Function.ExactRegisterParameters, Source);
        const size_t Declared = Function.Entry == Text ? 1 : 0;
        const size_t Observed = Function.Entry == Text ? 0 : 1;
        EXPECT_EQ(Function.Params.size(), Source ? Declared : Observed);
      }
    }
    const auto Unload = llvm::find_if(
        Result.MedFuncs, [&](const auto &F) { return F.Entry == Plt; });
    ASSERT_NE(Unload, Result.MedFuncs.end());
    // The helper actually reads x0. Its value is unspecified by the unload
    // contract and must never turn into zero or a new public parameter.
    ASSERT_EQ(Unload->CallInfos.size(), 1u);
    const auto &CallArgs = Unload->CallInfos.front().Args;
    ASSERT_EQ(CallArgs.size(), 1u);
    EXPECT_EQ(CallArgs.front().Kind,
              Source ? MedVar::Unspecified : MedVar::Param);
  }
}

TEST(AAPCS64CallContract, BoundWindowsResultsKeepFullWidthObservations) {
  class Bound final : public NullDebugContext {
  public:
    bool hasInfo() const override { return true; }
    llvm::ArrayRef<va_t> boundFunctionEntries() const override {
      static constexpr va_t Entries[] = {Text, Plt};
      return Entries;
    }
    std::optional<FunctionSym> resolveFunction(va_t Entry) const override {
      if (Entry != Text && Entry != Plt)
        return std::nullopt;
      FunctionSym F;
      F.Addr = Entry;
      F.Name = Entry == Text ? "entry_shim" : "entry_body";
      F.ExplicitEntryDeclaration = F.PlatformConvention = true;
      F.ReturnType = NdType::makeInt(4, true);
      F.Params = {{"driver", NdType::makePtr(NdType::makeVoid())},
                  {"path", NdType::makePtr(NdType::makeVoid())}};
      return F;
    }
  } Debug;
  for (bool WideUse : {false, true}) {
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    std::string IR = R"(
      target datalayout = "e-p:64:64-i64:64"
      declare i64 @entry_body(i64, i64)
      define i64 @entry_shim(i64 %driver, i64 %path) {
        %status = call i64 @entry_body(i64 %driver, i64 %path)
        ret i64 %status
      }
    )";
    if (WideUse)
      IR += R"(
        define void @observer(ptr %out) {
          %r = call i64 @entry_shim(i64 1, i64 2)
          store i64 %r, ptr %out
          ret void
        }
      )";
    auto Mod = llvm::parseAssemblyString(IR, Error, Context);
    ASSERT_TRUE(Mod);
    auto *Root = Mod->getFunction("entry_shim");
    rewrite_source::setOriginalVA(*Root, Text);
    rewrite_source::setOriginalVA(*Mod->getFunction("entry_body"), Plt);
    CEmitterOptions Options;
    Options.TheArch = Arch::AArch64;
    Options.Format = BinaryFormat::COFF;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*Mod, OS, Options, &Debug, nullptr, Root));
    const std::string Type = WideUse ? "uint64_t " : "int32_t ";
    EXPECT_NE(Source.find(Type + "entry_shim("), std::string::npos) << Source;
    EXPECT_NE(Source.find(Type + "entry_body("), std::string::npos) << Source;
  }
}

TEST(AAPCS64CallContract, ReadingOnlyTheSecondReturnWordStillRequiresTheBody) {
  constexpr va_t Callee = Text + 0x40;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 8)) / 4);
  for (const auto [WritesSecond, Split] :
       {std::pair{false, false}, {true, false}, {false, true}, {true, true}}) {
    const BinaryImage Image = makeImage(
        {{Text,
          Split ? std::vector<uint32_t>{PushFrame, SetFrame, Call, 0x14000002u,
                                        0xD503201Fu, 0xAA0103E0u, PopFrame, Ret}
                : std::vector<uint32_t>{PushFrame, SetFrame, Call, 0xAA0103E0u,
                                        PopFrame, Ret}},
         {Callee, WritesSecond
                      ? std::vector<uint32_t>{0xD37DF001u, 0x91001C00u, Ret}
                      : std::vector<uint32_t>{PushFrame, SetFrame,
                                              0xD63F0040u, // blr x2
                                              0x91001C00u, PopFrame, Ret}}},
        {{Text, "second_word"}, {Callee, "omitted_pair"}}, {});
    for (const auto &Entries :
         {std::set<va_t>{Text}, std::set<va_t>{Text, Callee}}) {
      const std::string Source = highC(Image, Entries);
      if (!WritesSecond) {
        EXPECT_EQ(Source.find("__int128"), std::string::npos) << Source;
        continue;
      }
      ASSERT_EQ(Source.find("unknown value"), std::string::npos) << Source;
      const std::string External = Entries.size() == 1 ? R"C(
unsigned __int128 omitted_pair(uint64_t x) {
  return (unsigned __int128)(x << 3) << 64 | (uint64_t)(x + 7);
}
)C"
                                                       : "";
      source_call_execution_test::compileAndRun(Source + External + R"C(
int main(void) {
  uint64_t values[] = {0, 1, 7, 0x123456789ABCDEF0, UINT64_MAX};
  for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); ++i)
    if ((uint64_t)second_word(values[i]) != (values[i] << 3))
      return 1;
  return 0;
}
)C");
    }
  }
}

TEST(AAPCS64CallContract, AReturnAddressStaysAnArgumentItsCalleeNeverReads) {
  // callee reads X0, X1 and X3, so X2 is a parameter its code never reads,
  // and caller passes it the return address it was entered with.  No
  // statement assigns that either, but C prints it as the return address it
  // is, which stays where an unknown value would pass as zero.
  constexpr va_t Callee = Text, Caller = Text + 0x20;
  const BinaryImage Img =
      makeImage({{Callee,
                  {
                      0x8B010000, // add x0, x0, x1
                      0x8B030000, // add x0, x0, x3
                      0xD65F03C0, // ret
                  }},
                 {Caller,
                  {
                      0xA9BF7BFD, // stp x29, x30, [sp, #-16]!
                      0x910003FD, // mov x29, sp
                      0xAA1E03E2, // mov x2, x30
                      0xD2800020, // mov x0, #1
                      0xD2800041, // mov x1, #2
                      0xD2800063, // mov x3, #3
                      0x97FFFFF2, // bl callee
                      0xA8C17BFD, // ldp x29, x30, [sp], #16
                      0xD65F03C0, // ret
                  }}},
                {{Callee, "callee"}, {Caller, "caller"}}, {});
  const std::string Source = highC(Img, {Callee, Caller});
  const std::string Call = body(Source, "caller");
  ASSERT_FALSE(Call.empty()) << Source;
  EXPECT_NE(Call.find("__builtin_return_address(0)"), std::string::npos)
      << Source;
}

TEST(AAPCS64CallContract, AConstantFormatSelectsIntegerAndVectorArguments) {
  constexpr va_t Format = 0x21000;
  const uint32_t Call = 0x94000000u | ((Plt - (Text + 20)) / 4);
  BinaryImage Image = makeImage(
      {{Text,
        {PushFrame, SetFrame, 0xAA0203E3u, // mov x3, x2
         adrp(2, Text + 12, Format), addX(2, 2, Format), Call, PopFrame, Ret}},
       {Plt, pltEntry(Plt, Got)}},
      {{Text, "format_values"}}, {"snprintf"});
  Segment Data;
  Data.Name = ".rodata";
  Data.VA = Format;
  const std::string FormatText = "%d %.2f";
  Data.Data.assign(FormatText.begin(), FormatText.end());
  Data.Data.push_back(0);
  Data.Size = Data.FileSz = Data.Data.size();
  Data.Flags = SegmentFlags::Readable;
  Image.Segments.push_back(std::move(Data));
  llvm::LLVMContext Context;
  const auto Result = run(Image, Context, {Text});
  ASSERT_TRUE(Result.Success) << Result.Error;
  const auto Bound = Result.FormattedCalls.find(Text + 20);
  ASSERT_NE(Bound, Result.FormattedCalls.end());
  ASSERT_EQ(Bound->second.Arguments.size(), 5u);
  EXPECT_TRUE(Bound->second.Arguments.back().Floating);
  const std::string Source = highC(Image, {Text});
  ASSERT_EQ(Source.find("unknown value"), std::string::npos) << Source;
  EXPECT_NE(Source.find("\"%d %.2f\""), std::string::npos) << Source;
  source_call_execution_test::compileAndRun(Source + R"C(
#include <string.h>
int main(void) {
  char text[32];
  int (*format)(char *, unsigned long, int, double) =
      (int (*)(char *, unsigned long, int, double))(void *)format_values;
  for (int i = -2; i != 3; ++i) {
    char expected[32];
    int n = snprintf(expected, sizeof expected, "%d %.2f", i, 3.25);
    if (format(text, sizeof text, i, 3.25) != n || strcmp(text, expected))
      return 1;
  }
  return 0;
}
)C");
}

TEST(AAPCS64CallContract, AFormatMustBeImmutableAndSupportedByTheTargetABI) {
  constexpr va_t Format = 0x21000;
  const uint32_t Call = 0x94000000u | ((Plt - (Text + 16)) / 4);
  for (unsigned Variant = 0; Variant != 5; ++Variant) {
    BinaryImage Image =
        makeImage({{Text,
                    {PushFrame, SetFrame, adrp(2, Text + 8, Format),
                     addX(2, 2, Format), Call, PopFrame, Ret}},
                   {Plt, pltEntry(Plt, Got)}},
                  {{Text, "format_values"}}, {"snprintf"});
    Segment Data;
    Data.Name = ".rodata";
    Data.VA = Format;
    const std::string FormatText = Variant == 1 ? "%Lf" : "%d %.2f";
    Data.Data.assign(FormatText.begin(), FormatText.end());
    Data.Data.push_back(0);
    Data.Size = Data.FileSz = Data.Data.size();
    Data.Flags = Variant == 0 ? SegmentFlags::Readable | SegmentFlags::Writable
                              : SegmentFlags::Readable;
    Image.Segments.push_back(std::move(Data));
    if (Variant == 2)
      Image.Format = BinaryFormat::MachO;
    if (Variant == 3)
      Image.Format = BinaryFormat::COFF;
    llvm::LLVMContext Context;
    const auto Result = run(Image, Context, {Text});
    ASSERT_TRUE(Result.Success) << Result.Error;
    EXPECT_EQ(Result.FormattedCalls.count(Text + 16), Variant == 4 ? 1u : 0u)
        << Variant;
  }
}

TEST(AAPCS64CallContract, AFormatInASavedRegisterBindsEachCallOfItsLoop) {
  // clang -O2 keeps a loop's format in X22, which each call preserves: every
  // printf of the loop passes that format and the one argument it names,
  // not whatever an earlier call left in X2.
  constexpr va_t Format = 0x21000;
  const uint32_t Call = 0x94000000u | ((Plt - (Text + 32)) / 4);
  const BinaryImage Image = [&] {
    BinaryImage Built =
        makeImage({{Text,
                    {PushFrame,
                     0xA9BF5BF3u, // stp x19, x22, [sp, #-16]!
                     SetFrame,
                     0x2A0003F3u, // mov w19, w0
                     adrp(22, Text + 16, Format), addX(22, 22, Format),
                     0xAA1603E0u, // loop: mov x0, x22
                     0x2A1303E1u, // mov w1, w19
                     Call,
                     0x71000673u, // subs w19, w19, #1
                     0x54FFFF81u, // b.ne loop
                     0xA8C15BF3u, // ldp x19, x22, [sp], #16
                     PopFrame,
                     0x2A1F03E0u, // mov w0, wzr
                     Ret}},
                   {Plt, pltEntry(Plt, Got)}},
                  {{Text, "count_down"}}, {"printf"});
    Segment Data;
    Data.Name = ".rodata";
    Data.VA = Format;
    const std::string FormatText = "%d\n";
    Data.Data.assign(FormatText.begin(), FormatText.end());
    Data.Data.push_back(0);
    Data.Size = Data.FileSz = Data.Data.size();
    Data.Flags = SegmentFlags::Readable;
    Built.Segments.push_back(std::move(Data));
    return Built;
  }();
  llvm::LLVMContext Context;
  const auto Result = run(Image, Context, {Text});
  ASSERT_TRUE(Result.Success) << Result.Error;
  const auto Bound = Result.FormattedCalls.find(Text + 32);
  ASSERT_NE(Bound, Result.FormattedCalls.end());
  EXPECT_EQ(Bound->second.Arguments.size(), 2u);
}

TEST(AAPCS64CallContract, ALandingPadKeepsTheSavedRegistersOfTheCallThatThrew) {
  // The loop's printf at 0x10 takes the format X22 holds on each way to it:
  // from the entry, around the loop, and through the landing pad the call
  // at 0x20 unwinds into, which the unwinder enters with the registers the
  // call preserves, in whatever order the blocks come: one whose only
  // predecessor comes later waits for it. A pad no one call is known to
  // unwind from, a block that does not end at its call, and a register calls
  // do not preserve each leave the format unknown.
  constexpr va_t Format = 0x21000;
  for (unsigned Case = 0; Case != 5; ++Case) {
    SCOPED_TRACE(Case);
    BinaryImage Image = makeImage({{Text, {Ret}}, {Plt, pltEntry(Plt, Got)}},
                                  {{Text, "loop_with_pad"}}, {"printf"});
    Segment Data;
    Data.Name = ".rodata";
    Data.VA = Format;
    const std::string FormatText = "%d\n";
    Data.Data.assign(FormatText.begin(), FormatText.end());
    Data.Data.push_back(0);
    Data.Size = Data.FileSz = Data.Data.size();
    Data.Flags = SegmentFlags::Readable;
    Image.Segments.push_back(std::move(Data));
    const uint64_t Kept = Case == 3 ? a64reg::X0 + 9 * 8 : a64reg::X22;
    const auto Op = [](NdOp Code, NdVar Output,
                       std::initializer_list<NdVar> Inputs, va_t Addr = 0) {
      LowOp O;
      O.Opcode = Code;
      O.Output = Output;
      O.Addr = Addr;
      for (const NdVar &Input : Inputs)
        O.addInput(Input);
      return O;
    };
    LowFunc F;
    F.Entry = Text;
    F.Blocks.resize(4);
    for (int I = 0; I < 4; ++I) {
      F.Blocks[I].Id = I;
      F.Blocks[I].StartAddr = Text + 0x10 * I;
    }
    F.Blocks[0].Ops = {
        Op(NdOp::COPY, NdVar::reg(Kept, 8), {NdVar::cst(Format, 8)})};
    F.Blocks[0].Succs = {1};
    F.Blocks[1].Preds = {0, 2, 3};
    F.Blocks[1].Ops = {
        Op(NdOp::COPY, NdVar::reg(a64reg::X0, 8), {NdVar::reg(Kept, 8)}),
        Op(NdOp::CALL, {}, {NdVar::cst(Plt, 8)}, Text + 0x10)};
    F.Blocks[1].Succs = {2};
    F.Blocks[2].Preds = {1};
    F.Blocks[2].Ops = {Op(NdOp::CALL, {}, {NdVar::cst(Plt, 8)}, Text + 0x20)};
    if (Case == 2)
      F.Blocks[2].Ops.push_back(Op(NdOp::COPY, NdVar::reg(a64reg::X0, 8),
                                   {NdVar::cst(0, 8)}, Text + 0x24));
    F.Blocks[2].Succs = {1};
    ExceptionalEdge Edge(2, F.Blocks[3].StartAddr,
                         Case == 1 ? ExceptionalEdgeKind::Unknown
                                   : ExceptionalEdgeKind::ItaniumCatchPad);
    F.Blocks[2].ExceptionalSuccs = {Edge};
    F.Blocks[3].ExceptionalPreds = {Edge};
    F.Blocks[3].Succs = {1};
    F.ModuleAnalysisRoots = {F.Entry, F.Blocks[3].StartAddr};
    if (Case == 4)
      std::swap(F.Blocks[1], F.Blocks[2]);
    std::map<va_t, FormattedCall> Calls;
    pipeline_detail::collectFormattedCalls(Image, F, Calls);
    EXPECT_EQ(Calls.count(Text + 0x10), Case == 0 || Case == 4 ? 1u : 0u);
  }
}

TEST(AAPCS64CallContract,
     ALandingPadReadsTheViewOfARegisterSavedBeforeTheCall) {
  // Apple Clang -O2: `mov x21, x0` keeps a parameter across the call that
  // throws, and the landing pad compares its W21 view. The pad has no
  // ordinary predecessor, only the call's exceptional edge: W21 must be
  // projected from the X21 written before the call, or the pad reads no
  // definition (a later block's load in HighC, a trap in LLVM C).
  const auto Op = [](NdOp Code, NdVar Output,
                     std::initializer_list<NdVar> Inputs, va_t Addr) {
    LowOp O;
    O.Opcode = Code;
    O.Output = Output;
    O.Addr = Addr;
    for (const NdVar &Input : Inputs)
      O.addInput(Input);
    return O;
  };
  LowFunc F;
  F.Entry = Text;
  F.Name = "pad_reads_saved_view";
  F.Blocks.resize(4);
  for (int I = 0; I < 4; ++I) {
    F.Blocks[I].Id = I;
    F.Blocks[I].StartAddr = Text + 0x10 * I;
    F.Blocks[I].EndAddr = Text + 0x10 * I + 0x10;
  }
  F.Blocks[0].Ops = {Op(NdOp::COPY, NdVar::reg(a64reg::X0 + 21 * 8, 8),
                        {NdVar::reg(a64reg::X0, 8)}, Text)};
  F.Blocks[0].Succs = {1};
  F.Blocks[1].Preds = {0};
  F.Blocks[1].Ops = {Op(NdOp::CALL, {}, {NdVar::cst(Plt, 8)}, Text + 0x10)};
  F.Blocks[1].Succs = {3};
  ExceptionalEdge Edge(1, F.Blocks[2].StartAddr,
                       ExceptionalEdgeKind::ItaniumCatchPad);
  Edge.SourceVA = Text + 0x10;
  F.Blocks[1].ExceptionalSuccs = {Edge};
  F.Blocks[2].ExceptionalPreds = {Edge};
  F.Blocks[2].Ops = {Op(NdOp::COPY, NdVar::tmp(0x100, 4),
                        {NdVar::reg(a64reg::X0 + 21 * 8, 4)}, Text + 0x20),
                     Op(NdOp::RETURN, {}, {NdVar::tmp(0x100, 4)}, Text + 0x24)};
  F.Blocks[3].Preds = {1};
  F.Blocks[3].Ops = {Op(NdOp::RETURN, {}, {NdVar::cst(0, 8)}, Text + 0x30)};
  F.ModuleAnalysisRoots = {F.Entry, F.Blocks[2].StartAddr};
  const MedFunc Med = LowToMedConverter().convert(F, Arch::AArch64);
  bool Projected = false;
  for (const MedBlock &Block : Med.Blocks)
    if (Block.StartAddr == Text)
      for (const MedOp &Written : Block.Ops)
        Projected |= Written.Output.Kind == MedVar::Reg &&
                     Written.Output.RegOff == a64reg::X0 + 21 * 8 &&
                     Written.Output.Size == 4;
  EXPECT_TRUE(Projected);
}

TEST(AAPCS64CallContract, AFormatJoinedWithAnUnreachedCycleStaysUnknown) {
  // Blocks 2 and 3 loop with no edge into them, and 3 also leads to the
  // printf at 0x10, which the entry reaches with the format in X22. Nothing
  // reaches the cycle, so nothing says what it leaves in X22: it may be
  // entered with anything, and the call binds no format.
  constexpr va_t Format = 0x21000;
  BinaryImage Image = makeImage({{Text, {Ret}}, {Plt, pltEntry(Plt, Got)}},
                                {{Text, "unreached_cycle"}}, {"printf"});
  Segment Data;
  Data.Name = ".rodata";
  Data.VA = Format;
  const std::string FormatText = "%d\n";
  Data.Data.assign(FormatText.begin(), FormatText.end());
  Data.Data.push_back(0);
  Data.Size = Data.FileSz = Data.Data.size();
  Data.Flags = SegmentFlags::Readable;
  Image.Segments.push_back(std::move(Data));
  for (const bool Reached : {false, true}) {
    SCOPED_TRACE(Reached);
    const auto Op = [](NdOp Code, NdVar Output,
                       std::initializer_list<NdVar> Inputs, va_t Addr = 0) {
      LowOp O;
      O.Opcode = Code;
      O.Output = Output;
      O.Addr = Addr;
      for (const NdVar &Input : Inputs)
        O.addInput(Input);
      return O;
    };
    LowFunc F;
    F.Entry = Text;
    F.Blocks.resize(4);
    for (int I = 0; I < 4; ++I) {
      F.Blocks[I].Id = I;
      F.Blocks[I].StartAddr = Text + 0x10 * I;
    }
    F.Blocks[0].Ops = {
        Op(NdOp::COPY, NdVar::reg(a64reg::X22, 8), {NdVar::cst(Format, 8)})};
    F.Blocks[0].Succs = {1};
    F.Blocks[1].Preds = {0, 3};
    F.Blocks[1].Ops = {
        Op(NdOp::COPY, NdVar::reg(a64reg::X0, 8), {NdVar::reg(a64reg::X22, 8)}),
        Op(NdOp::CALL, {}, {NdVar::cst(Plt, 8)}, Text + 0x10)};
    F.Blocks[2].Preds = {3};
    F.Blocks[2].Succs = {3};
    F.Blocks[3].Preds = {2};
    F.Blocks[3].Succs = {1, 2};
    // The control: the entry also leads into the cycle, which keeps X22.
    if (Reached) {
      F.Blocks[0].Succs.push_back(2);
      F.Blocks[2].Preds.push_back(0);
    }
    std::map<va_t, FormattedCall> Calls;
    pipeline_detail::collectFormattedCalls(Image, F, Calls);
    EXPECT_EQ(Calls.count(Text + 0x10), Reached ? 1u : 0u);
  }
}

TEST(AAPCS64CallContract, AnIndirectObjectReturnHasNoFabricatedScalarResult) {
  class Header : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != Text)
        return std::nullopt;
      FunctionSym Function;
      Function.Name = "copy_result";
      Function.ReturnType = NdType::makeStruct(
          {NdType::makeInt(8), NdType::makeInt(8), NdType::makeInt(8)});
      Function.ReturnType->Passing = NdRecordPassing::ByValue;
      Function.Params = {{"a", NdType::makeInt(8)},
                         {"b", NdType::makeInt(8)},
                         {"c", NdType::makeInt(8)}};
      return Function;
    }
  } Debug;
  const BinaryImage Image =
      makeImage({{Text, {0xF9000100u, 0xF9000501u, 0xF9000902u, Ret}}},
                {{Text, "copy_result"}}, {});
  llvm::LLVMContext Context;
  const auto Result = run(Image, Context, {Text});
  ASSERT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream Output(Source);
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, Options, &Debug));
  EXPECT_NE(Source.find("void copy_result("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("unknown value"), std::string::npos) << Source;
  source_call_execution_test::compileAndRun(Source + R"C(
int main(void) {
  uint64_t result[3] = {0};
  copy_result(7, 11, 13, (void *)result);
  return result[0] != 7 || result[1] != 11 || result[2] != 13;
}
)C");
}

TEST(AAPCS64CallContract, ReadingW8DoesNotReplaceTheIndirectResultPointer) {
  constexpr va_t Callee = Text + 0x80;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 16)) / 4);
  BinaryImage Image =
      makeImage({{Text,
                  {0xA9BD7BFDu, SetFrame, // 48-byte frame
                   0x910043E8u,           // add x8, sp, #16
                   0xB9002FE8u,           // str w8, [sp, #44] (reads W8)
                   Call, 0xA94107E0u,     // ldp x0, x1, [sp, #16]
                   0xF94013E2u,           // ldr x2, [sp, #32]
                   0x8B010000u, 0x8B020000u, 0xA8C37BFDu, Ret}},
                 {Callee,
                  {0xF9000100u, 0x91000401u, 0xF9000501u, 0x91000802u,
                   0xF9000902u, Ret}}},
                {{Text, "sum_triplet"}, {Callee, "fill_triplet"}}, {});
  const std::string Source = highC(Image, {Text, Callee});
  ASSERT_EQ(Source.find("unknown value"), std::string::npos) << Source;
  source_call_execution_test::compileAndRun(Source + R"C(
int main(void) {
  uint64_t values[] = {0, 1, 17, 0xFFFFFFFF};
  for (unsigned i = 0; i != sizeof(values) / sizeof(values[0]); ++i)
    if ((uint64_t)sum_triplet(values[i]) != 3 * values[i] + 3)
      return 1;
  return 0;
}
)C");
}

TEST(AAPCS64CallContract, AClosureHandsOnItsResultBuffer) {
  // forward receives its caller's result buffer in x8 and hands it to the
  // function that fills it as that one's first argument: `mov x0, x8;
  // b fill_pair`. Its x8 is an input, not a register without a value.
  constexpr va_t Forward = Text + 0x40, Fill = Text + 0x80;
  const uint32_t Call = 0x94000000u | ((Forward - (Text + 16)) / 4);
  const uint32_t Jump = 0x14000000u | ((Fill - (Forward + 4)) / 4);
  BinaryImage Image = makeImage(
      {{Text,
        {0xA9BD7BFDu, SetFrame, // 48-byte frame
         0xAA0003E1u,           // mov x1, x0
         0x910043E8u,           // add x8, sp, #16
         Call, 0xA94107E0u,     // ldp x0, x1, [sp, #16]
         0x8B010000u,           // add x0, x0, x1
         0xA8C37BFDu, Ret}},
       {Forward, {0xAA0803E0u, Jump}}, // mov x0, x8; b fill_pair
       {Fill,
        {0xF9000001u, // str x1, [x0]
         0x91000422u, // add x2, x1, #1
         0xF9000402u, // str x2, [x0, #8]
         Ret}}},
      {{Text, "sum_pair"}, {Forward, "forward"}, {Fill, "fill_pair"}}, {});
  const std::string Source = highC(Image, {Text, Forward, Fill});
  ASSERT_EQ(Source.find("no definition"), std::string::npos) << Source;
  ASSERT_EQ(Source.find("unknown value"), std::string::npos) << Source;
  source_call_execution_test::compileAndRun(Source + R"C(
int main(void) {
  uint64_t values[] = {0, 1, 17, 0xFFFFFFFF};
  for (unsigned i = 0; i != sizeof(values) / sizeof(values[0]); ++i)
    if ((uint64_t)sum_pair(values[i]) != 2 * values[i] + 1)
      return 1;
  return 0;
}
)C");
}

TEST(AAPCS64CallContract, IndirectResultsKeepFloatingInputsBeforeTheBuffer) {
  constexpr va_t Callee = Text + 0x80;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 20)) / 4);
  BinaryImage Image = makeImage(
      {{Text,
        {0xA9BD7BFDu, SetFrame, 0xD28000E0u, 0x1E229000u, // X0=7, S0=5
         0x910043E8u, Call, // X8 is the result buffer, after the FP input
         0xB9401BE0u, 0xF9400BE1u, 0x0B010000u, 0xA8C37BFDu, Ret}},
       {Callee, {0xF9000100u, 0x1E380001u, 0xB9000901u, Ret}}},
      {{Text, "read_float_buffer"}, {Callee, "write_float_buffer"}}, {});
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
    Image.Format = Format;
    Image.ExceptionMetadata.Functions.clear();
    if (Format == BinaryFormat::ELF) {
      // An ordinary entry's scalar parameters remain the same when the
      // omitted body has an unwind record but no authenticated personality.
      ExceptionFunction Unwind;
      Unwind.CodeRange = {Callee, Callee + 16};
      Unwind.Encoding = ExceptionEncoding::DwarfFDE;
      Unwind.ParseStatus = ExceptionParseStatus::Complete;
      Image.ExceptionMetadata.Functions.push_back(std::move(Unwind));
    }
    SCOPED_TRACE(static_cast<int>(Format));
    for (bool OmitCallee : {false, true}) {
      SCOPED_TRACE(OmitCallee);
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = {Text};
        if (!OmitCallee)
          Options.OnlyFunctionEntries.insert(Callee);
        Options.LiftMode = Options.SourceProjection = LLVM;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        const auto Caller = llvm::find_if(
            Result.MedFuncs, [](const MedFunc &F) { return F.Entry == Text; });
        ASSERT_NE(Caller, Result.MedFuncs.end());
        ASSERT_EQ(Caller->CallInfos.size(), 1u);
        const auto &Info = Caller->CallInfos.front();
        ASSERT_EQ(Info.Args.size(), 3u);
        EXPECT_EQ(Info.IntegerRegisterArgCount, 1);
        EXPECT_EQ(Info.FloatingRegisterArgCount, 1);
        EXPECT_EQ(Info.ArgReadBytes, (std::vector<uint16_t>{0, 4, 0}));
        EXPECT_EQ(Info.Args.back().Size, 8);
        if (OmitCallee) {
          ASSERT_TRUE(Info.SourceCalleeType);
          ASSERT_EQ(Info.SourceCalleeType->ParamTypes.size(), 3u);
          EXPECT_EQ(Info.SourceCalleeType->ParamTypes[1]->Kind,
                    NdTypeKind::Float);
          EXPECT_EQ(Info.SourceCalleeType->ParamTypes[1]->Size, 4);
          EXPECT_EQ(Info.SourceCalleeType->ParamTypes[2]->Kind,
                    NdTypeKind::Ptr);
        }
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        ASSERT_TRUE(LLVM
                        ? LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                              nullptr, &Image)
                        : HighCEmitter().emit(Result.HighFuncs, Out, COptions));
        if (OmitCallee) {
          // An independently supplied implementation must agree with the
          // omitted callee's projected C signature, including its low FP lane.
          // LLVM C built for AArch64 hands the buffer over in X8, as the
          // native callee takes it (AArch64ResultStorageC.h).
          if (LLVM)
            Source += "\n#if defined(__aarch64__)\n" +
                      std::string(kNativeFloatBufferWriter) + "#else";
          Source += LLVM ? "\nuint64_t write_float_buffer(uint64_t value, "
                         : "\nint64_t write_float_buffer(int64_t value, ";
          Source += R"C(float input, void *buffer) {
  *(uint64_t *)buffer = value;
  *(int32_t *)((char *)buffer + 8) = (int32_t)input;
  return value;
}
)C";
          if (LLVM)
            Source += "#endif\n";
        }
        Source += "\nint main(void) { return read_float_buffer() != 12; }\n";
        for (const char *Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              Source, {Level, kResultStorageRoutine});
      }
    }
  }
}

/// The C of the functions at \p Entries of \p Img that runs: LLVM C, or
/// HighC in its plain form, with the support files it calls in \p Support.
std::string executableC(const BinaryImage &Img, std::set<va_t> Entries,
                        bool LLVM, std::set<std::string> &Support,
                        bool NoOpt = false) {
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  Options.OnlyFunctionEntries = std::move(Entries);
  Options.LiftMode = Options.SourceProjection = LLVM;
  Options.NoOpt = NoOpt;
  const auto Result = Pipeline().run(Img, Context, Options);
  EXPECT_TRUE(Result.Success) << Result.Error;
  if (!Result.Success)
    return {};
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions COptions;
  COptions.TheArch = Img.Arch;
  COptions.Format = Img.Format;
  COptions.Image = &Img;
  COptions.StructuredExceptionSyntax = false;
  COptions.SupportFiles = &Support;
  EXPECT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                         nullptr, &Img)
                   : HighCEmitter().emit(Result.HighFuncs, Out, COptions));
  return Source;
}

// Each step consumes its predecessor in the rotate and in the XOR. The
// register file widens each word result to Xn before the next Wn read.
TEST(AAPCS64CallContract, SharedWordRoundsUseTheirPreviousRegisterValues) {
  std::vector<uint32_t> Code;
  for (unsigned I = 0; I != 8; ++I)
    Code.insert(Code.end(), {0x13803C03u,   // ror w3, w0, #15
                             0x4A010001u,   // eor w1, w0, w1
                             0x4B030021u,   // sub w1, w1, w3
                             0x13812C23u,   // ror w3, w1, #11
                             0x4A000020u,   // eor w0, w1, w0
                             0x4B030000u}); // sub w0, w0, w3
  Code.push_back(Ret);
  const auto Image = makeImage({{Text, Code}}, {{Text, "mix_words"}}, {});
  constexpr const char *Oracle = R"C(
int main(void) {
  const uint32_t xs[] = {0, 1, 0x80000000u, 0x7fffffffu, 0xfffffff1u, 0xffffffffu};
  for (unsigned i = 0; i < sizeof(xs) / sizeof(xs[0]); ++i) {
    for (unsigned j = 0; j < sizeof(xs) / sizeof(xs[0]); ++j) {
      uint32_t a = xs[i], b = xs[j];
      for (unsigned n = 0; n != 8; ++n) {
        b = (a ^ b) - ((a >> 15) | (a << 17));
        a = (a ^ b) - ((b >> 11) | (b << 21));
      }
      if ((uint32_t)mix_words(xs[i], xs[j]) != a) return 1;
    }
  }
  return 0;
}
)C";
  for (bool LLVM : {false, true})
    for (bool NoOpt : {false, true}) {
      if (!LLVM && NoOpt)
        continue;
      SCOPED_TRACE(::testing::Message() << "LLVM=" << LLVM << " O0=" << NoOpt);
      std::set<std::string> Support;
      const auto Source = executableC(Image, {Text}, LLVM, Support, NoOpt);
      ASSERT_FALSE(Source.empty());
      for (auto Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(Source + Oracle, {Level});
    }
}

/// take_pair hands fill_pair storage of its frame in X8, as AAPCS64 hands a
/// callee storage for a result it returns in memory, and adds the two words
/// fill_pair stores there: its argument and the next number.
constexpr va_t PairFiller = Text + 0x80;
BinaryImage pairStorageImage() {
  const uint32_t Call = 0x94000000u | ((PairFiller - (Text + 16)) / 4);
  return makeImage({{Text,
                     {0xA9BD7BFDu, SetFrame, // 48-byte frame
                      0xD28000E0u,           // mov x0, #7
                      0x910043E8u,           // add x8, sp, #16
                      Call, 0xA94107E0u,     // ldp x0, x1, [sp, #16]
                      0x8B010000u, 0xA8C37BFDu, Ret}},
                    {PairFiller,
                     {0xF9000100u, // str x0, [x8]
                      0x91000401u, // add x1, x0, #1
                      0xF9000501u, // str x1, [x8, #8]
                      Ret}}},
                   {{Text, "take_pair"}, {PairFiller, "fill_pair"}}, {});
}

TEST(AAPCS64CallContract, TailForwardersKeepTheIncomingResultStorage) {
  // Neither tail forwarder mentions X8. The leaf's stores and the caller's
  // three independent loads establish where all the result bytes go.
  constexpr va_t Outer = Text + 0x40, Inner = Text + 0x80, Fill = Text + 0xC0;
  const uint32_t Call = 0x94000000u | ((Outer - (Text + 16)) / 4);
  const uint32_t First = 0x14000000u | ((Inner - Outer) / 4);
  const uint32_t Last = 0x14000000u | ((Fill - (Inner + 24)) / 4);
  const BinaryImage Image =
      makeImage({{Text,
                  {0xA9BD7BFDu, SetFrame, // 48-byte frame
                   0xD28000E0u,           // mov x0, #7
                   0x910043E8u,           // add x8, sp, #16
                   Call, 0xA94107E0u,     // ldp x0, x1, [sp, #16]
                   0xF94013E2u,           // ldr x2, [sp, #32]
                   0x8B010000u, 0x8B020000u, 0xA8C37BFDu, Ret}},
                 {Outer, {First}},
                 {Inner,
                  {0xD503233Fu, PushFrame, SetFrame, // paciasp
                   0x52800141u,                      // mov w1, #10
                   PopFrame, 0xD50323BFu, Last}},    // autiasp; b fill
                 {Fill,
                  {0xA9000500u, // stp x0, x1, [x8]
                   0x8B010002u, // add x2, x0, x1
                   0xF9000902u, // str x2, [x8, #16]
                   Ret}}},
                {{Text, "take_words"},
                 {Outer, "first_hop"},
                 {Inner, "second_hop"},
                 {Fill, "fill_words"}},
                {});
  for (auto [LLVM, NoOpt] :
       {std::pair{false, false}, {true, false}, {true, true}}) {
    SCOPED_TRACE(LLVM);
    SCOPED_TRACE(NoOpt);
    std::set<std::string> Support;
    const std::string Code =
        executableC(Image, {Text, Outer, Inner, Fill}, LLVM, Support, NoOpt);
    ASSERT_EQ(Code.find("__builtin_trap("), std::string::npos) << Code;
    for (const char *Name : {"first_hop", "second_hop", "fill_words"})
      ASSERT_NE(Code.find(std::string("neverd_x8_body_") + Name + "("),
                std::string::npos)
          << Code;
    EXPECT_TRUE(Support.empty());
    for (const char *Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Code + "\nint main(void) { return take_words() != 34; }\n", {Level});
  }
}

TEST(AAPCS64CallContract, OnlyAnUntouchedRegisterOnATailEdgeIsForwarded) {
  constexpr va_t Callee = Text + 0x80;
  const uint32_t Jump = 0x14000000u | ((Callee - (Text + 4)) / 4);
  for (const std::vector<uint32_t> &Words :
       {std::vector<uint32_t>{0xAA0003E8u, Jump}, // mov x8, x0
        std::vector<uint32_t>{0x52800108u, Jump}, // mov w8, #8
        std::vector<uint32_t>{PushFrame, Jump | 0x80000000u, PopFrame, Ret},
        std::vector<uint32_t>{0x94000008u, Jump}}) {
    const BinaryImage Image = makeImage(
        {{Text, Words},
         {Text + 32, {Ret}},
         {Callee, {0xF9000100u, 0xF9000500u, 0xF9000900u, Ret}}},
        {{Text, "wrapper"}, {Text + 32, "other"}, {Callee, "write_words"}}, {});
    llvm::LLVMContext Context;
    const auto Result = run(Image, Context, {Text, Text + 32, Callee});
    ASSERT_TRUE(Result.Success) << Result.Error;
    const auto Entry = llvm::find_if(
        Result.MedFuncs, [](const MedFunc &F) { return F.Entry == Text; });
    ASSERT_NE(Entry, Result.MedFuncs.end());
    const auto Storage = getTargetRegInfo(Arch::AArch64).indirectResultReg();
    EXPECT_TRUE(llvm::none_of(
        Entry->Params, [&](const MedVar &P) { return P.RegOff == Storage; }));
  }
}

TEST(AAPCS64CallContract, AFunctionTakingResultStorageKeepsANativeEntry) {
  const BinaryImage Image = pairStorageImage();
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::set<std::string> Support;
    const std::string Source =
        executableC(Image, {Text, PairFiller}, LLVM, Support);
    // The symbol names an entry that takes the storage in X8 and hands it
    // to the body in the register the body's C takes it in, X1; the caller
    // calls the body, as C calls it.
    llvm::SmallVector<llvm::StringRef> Lines;
    llvm::StringRef(Source).split(Lines, '\n');
    const auto Body = llvm::find_if(Lines, [](llvm::StringRef Line) {
      return Line.contains(" neverd_x8_body_fill_pair(") &&
             Line.trim().ends_with("{");
    });
    ASSERT_NE(Body, Lines.end()) << Source;
    EXPECT_TRUE(Body->starts_with("static __attribute__((used)) ")) << Source;
    EXPECT_NE(Source.find("#if __neverd_aarch64_x8"), std::string::npos)
        << Source;
    EXPECT_NE(Source.find("mov x1, x8\\n\\tb \" __neverd_x8_symbol("
                          "neverd_x8_body_fill_pair)"),
              std::string::npos)
        << Source;
    EXPECT_NE(body(Source, "take_pair").find("neverd_x8_body_fill_pair("),
              std::string::npos)
        << Source;
    EXPECT_EQ(Source.find("__builtin_choose_expr"), std::string::npos)
        << Source;
    EXPECT_TRUE(Support.empty());
    source_call_execution_test::compileAndRun(Source + R"C(
struct pair_storage { uint64_t first, second, unused; };
int main(void) {
  if (take_pair() != 15)
    return 1;
#if defined(__aarch64__)
  /* C hands a record this large storage in X8 too. */
  struct pair_storage pair =
      ((struct pair_storage (*)(uint64_t))(void *)fill_pair)(20);
  if (pair.first != 20 || pair.second != 21)
    return 2;
#endif
  return 0;
}
)C");
  }
}

TEST(AAPCS64CallContract, ResultCallsReadOnlySuppliedStackWords) {
  for (unsigned Count = 0; Count <= 8; ++Count) {
    SCOPED_TRACE(Count);
    std::vector<std::string> Types(Count, "uint64_t");
    std::vector<std::string> Values(Count, "3");
    // V0 consumes no X register. The bridge's two leading arguments
    // displace only the seventh and eighth integer words to the stack.
    Types.emplace_back("double");
    Values.emplace_back("2.5");
    const auto Call =
        aarch64ResultCallC("void", "store", "out", Types, Values, Count);
    const auto *Expected = Count <= 6 ? "neverd_aarch64_call_with_result_regs)"
                           : Count == 7
                               ? "neverd_aarch64_call_with_result_one_slot)"
                               : "neverd_aarch64_call_with_result)";
    EXPECT_NE(Call.find(Expected), std::string::npos) << Call;
  }
}

TEST(AAPCS64CallContract, StackedResultStoragePreservesAllOrdinaryWords) {
  // Two ordinary words on the stack leave no padding for the result pointer.
  // The entry must allocate its own frame, not append to its caller's frame.
  std::string Source = "#include <stdint.h>\n";
  Source += kAArch64ResultStorageCHeader;
  std::string Params;
  std::vector<std::string> Names, Values;
  for (unsigned I = 0; I < 10; ++I) {
    Names.push_back("a" + std::to_string(I));
    Values.push_back(std::to_string(I + 1));
    Params += "uint64_t " + Names.back() + ", ";
  }
  Params += "void *out";
  Names.push_back("out");
  Source += "static __attribute__((used)) void write_words(" + Params + R"C() {
  uint64_t *p = out;
  p[0] = a0 + 10 * a1 + 100 * a2;
  p[1] = a3 + a4 + a5 + a6 + a7;
  p[2] = a8 * 100 + a9;
}
)C";
  Source += aarch64ResultEntryC("void store(" + Params + ")", "store", 10,
                                "write_words", Names, false);
  Source += "\nint main(void) {\n  uint64_t words[3] = {0};\n  ";
  Source +=
      aarch64ResultCallC("void", "store", "words",
                         std::vector<std::string>(10, "uint64_t"), Values, 10);
  Source += R"C(;
  return words[0] != 321 || words[1] != 30 || words[2] != 910;
}
)C";
  for (const char *Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Source,
                                              {Level, kResultStorageRoutine});
}

TEST(AAPCS64CallContract, OnlyFixedFullStackWordsCanPrecedeResultStorage) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
target triple = "arm64-apple-darwin"
define void @full(i64,i64,i64,i64,i64,i64,i32,i64,i64,ptr) #0 { ret void }
define void @packed(i64,i64,i64,i64,i64,i64,i32,i64,i32,ptr) #0 { ret void }
define void @varied(i64,i64,i64,i64,i64,i64,i32,i64,i64,ptr,...) #0 { ret void }
attributes #0 = { "neverd.aarch64.indirect-result-param"="9" }
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  const auto Refusals = stateAArch64IndirectResults(*Module);
  ASSERT_EQ(Refusals.size(), 2u);
  EXPECT_EQ(Refusals[0].Function, "packed");
  EXPECT_EQ(Refusals[1].Function, "varied");
  EXPECT_TRUE(
      Module->getFunction("full")->hasFnAttribute(kAArch64IndirectResultEntry));
}

TEST(AAPCS64CallContract, ACallToCodeOutsideTheUnitHandsItsStorageInX8) {
  const BinaryImage Image = pairStorageImage();
  // fill_pair as native code: in another unit, which takes the storage in
  // X8 where it is built for AArch64, as C's last parameter elsewhere.
  llvm::SmallString<128> Filler;
  ASSERT_FALSE(
      llvm::sys::fs::createTemporaryFile("neverd-fill-pair", "c", Filler));
  llvm::FileRemover RemoveFiller(Filler);
  {
    std::error_code EC;
    llvm::raw_fd_ostream Out(Filler, EC);
    ASSERT_FALSE(EC);
    Out << R"C(#include <stdint.h>
#if defined(__aarch64__)
__attribute__((naked)) void fill_pair(void) {
  __asm__ volatile("str x0, [x8]\n\tadd x1, x0, #1\n\tstr x1, [x8, #8]\n\tret");
}
#else
uint64_t fill_pair(uint64_t value, void *storage) {
  ((uint64_t *)storage)[0] = value;
  ((uint64_t *)storage)[1] = value + 1;
  return value;
}
#endif
)C";
  }
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::set<std::string> Support;
    const std::string Source = executableC(Image, {Text}, LLVM, Support);
    EXPECT_NE(Source.find("__builtin_choose_expr(__neverd_aarch64_x8, "),
              std::string::npos)
        << Source;
    EXPECT_EQ(Support,
              (std::set<std::string>{"neverd_abi.h", "neverd_abi_aarch64.S"}));
    for (const char *Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Source + kRoutineOfEightArguments,
          {Level, Filler.str(), kResultStorageRoutine});
  }
}

TEST(AAPCS64CallContract, OmittedScalarFloatingResultKeepsItsParameterTypes) {
  constexpr va_t Callee = Text + 0x80;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 16)) / 4);
  for (bool Double : {false, true})
    for (bool Recursive : {false, true}) {
      SCOPED_TRACE(Double);
      SCOPED_TRACE(Recursive);
      std::vector<uint32_t> Body =
          Double ? std::vector<uint32_t>{0x1E620001u, 0x1E612800u, Ret}
                 : std::vector<uint32_t>{0x1E220001u, 0x1E212800u, Ret};
      if (Recursive)
        Body = {PushFrame,
                SetFrame,
                Double ? 0x1E604001u : 0x1E204001u, // S1/D1 = S0/D0
                0x7100001Fu,
                0x5400008Du, // cmp w0, 0; b.le done
                0x52800000u,
                0x97FFFFFAu,                        // w0 = 0; bl self
                Double ? 0x1E602800u : 0x1E202800u, // result += result
                PopFrame,
                Ret};
      auto Image = makeImage(
          {{Text,
            {PushFrame, SetFrame, 0x2A0003E0u, // mov w0, w0
             Double ? 0x1E629000u : 0x1E229000u, Call,
             Double ? 0x1E780000u : 0x1E380000u, PopFrame, Ret}}, // S0/D0 = 5
           {Callee, Body}},
          {{Text, "use_scalar_float"}, {Callee, "scalar_float_result"}}, {});
      for (auto Format :
           {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
        Image.Format = Format;
        SCOPED_TRACE(static_cast<int>(Format));
        for (bool LLVM : {false, true}) {
          SCOPED_TRACE(LLVM);
          PipelineAnalysisCache Cache;
          for (bool Omit : {true, false, true}) {
            SCOPED_TRACE(Omit);
            llvm::LLVMContext Context;
            PipelineOptions Options;
            Options.EmitDumpOutput = false;
            Options.OnlyFunctionEntries = {Text};
            if (!Omit)
              Options.OnlyFunctionEntries.insert(Callee);
            Options.AnalysisCache = &Cache;
            Options.LiftMode = Options.SourceProjection = LLVM;
            auto Result = Pipeline().run(Image, Context, Options);
            ASSERT_TRUE(Result.Success) << Result.Error;
            std::string Source;
            llvm::raw_string_ostream Out(Source);
            CEmitterOptions COptions;
            COptions.TheArch = Image.Arch;
            COptions.Format = Image.Format;
            COptions.Image = &Image;
            ASSERT_TRUE(
                LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                           nullptr, &Image)
                     : HighCEmitter().emit(Result.HighFuncs, Out, COptions));
            if (Omit) {
              const std::string Floating = Double ? "double" : "float";
              Source += "\n" + Floating + " scalar_float_result(";
              Source += LLVM ? "uint32_t integer, " : "int32_t integer, ";
              Source += Floating + " value) { return ";
              Source +=
                  Recursive
                      ? "(int32_t)integer > 0 ? value + value : value; }\n"
                      : "(" + Floating + ")(int32_t)integer + value; }\n";
            }
            Source += Recursive ? "\n#define EXPECTED(x) ((x) > 0 ? 10 : 5)\n"
                                : "\n#define EXPECTED(x) ((x) + 5)\n";
            Source += R"C(
int main(void) {
  int32_t values[] = {0, 1, -7, 100};
  for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); ++i)
    if ((int32_t)use_scalar_float(values[i]) != EXPECTED(values[i]))
      return 1;
  return 0;
}
)C";
            for (const char *Level : {"-O0", "-O2"})
              source_call_execution_test::compileAndRun(Source, {Level});
          }
        }
      }
    }
}

void runCleanupFrameSource(const std::string &Source,
                           bool FrameAddress = true) {
  const std::string Providers = R"C(
#include <stdint.h>
#include <stdio.h>
static bool should_throw;
static int cleaned;
static int64_t saved_value;
static int fixture_getchar(void) {
  if (should_throw) {
    ++saved_value;
    throw 42;
  }
  return 0;
}
static int fixture_putchar(int value) { cleaned = value; return value; }
#undef getchar
#undef putchar
#define getchar fixture_getchar
#define putchar fixture_putchar
)C";
  // The saved pointer is live across the throwing call. Its pointee can
  // change there, so an early load or a read from the frame is incorrect.
  const std::string Call = FrameAddress ? R"C(
    const int expected = 7;
    auto invoke = [&] { return protected_value(7, branch); };
)C"
                                        : R"C(
    saved_value = 20 + branch;
    const int expected = 21 + branch;
    auto invoke = [&] { return protected_value(7, branch, &saved_value); };
)C";
  source_call_execution_test::compileAndRun(Providers + Source + R"C(
int main(void) {
  for (int branch = 0; branch != 2; ++branch) {
)C" + Call + R"C(
    should_throw = false;
    cleaned = 0;
    if (invoke() != 7 || cleaned) return 1;
    should_throw = true;
    try { invoke(); return 2; }
    catch (int value) { if (value != 42 || cleaned != expected) return 3; }
  }
  return 0;
}
)C",
                                            {"--driver-mode=g++", "-x", "c++",
                                             "-std=c++20"});
}

TEST(AAPCS64CallContract, CxxCleanupUsesTheFrameAtTheThrowingCall) {
  const auto Call = [](va_t At, va_t Target) {
    return 0x94000000u |
           (static_cast<uint32_t>((Target - At) / 4) & 0x3FFFFFFu);
  };
  BinaryImage Image = makeImage(
      {{Text,
        {0xA9BE7BFDu, SetFrame, 0xF9000BE0u, // frame; local = x0
         0xB4000061u,                        // cbz x1, +12
         Call(Text + 16, Plt), 0x14000002u, Call(Text + 24, Plt), 0xF9400BE0u,
         0xA8C27BFDu, Ret, 0xAA0003F3u,
         0xF9400BA0u, // pad: save exception; x0 = fp[16]
         Call(Text + 48, Plt + 16), 0xAA1303E0u, Call(Text + 56, Plt + 32)}},
       {Plt, pltEntry(Plt, Got)},
       {Plt + 16, pltEntry(Plt + 16, Got + 8)},
       {Plt + 32, pltEntry(Plt + 32, Got + 16)}},
      {{Text, "protected_value"}}, {"getchar", "putchar", "_Unwind_Resume"});
  ExceptionFunction EH;
  EH.CodeRange = {Text, Text + 60};
  EH.Encoding = ExceptionEncoding::DwarfFDE;
  EH.ParseStatus = ExceptionParseStatus::Complete;
  EH.Personality = ExceptionPersonality::GxxPersonalityV0;
  EH.Itanium.emplace();
  EH.Itanium->IsCallSiteAddressForm = true;
  ItaniumCallSite Site;
  // The machine range includes the epilogue, whose restored FP is different
  // from the FP at either call. The C++ clause runs only when a call throws.
  Site.GuardedRange = {Text + 12, Text + 40};
  Site.LandingPadVA = Text + 40;
  EH.Itanium->CallSites.push_back(Site);
  Image.ExceptionMetadata.Functions.push_back(std::move(EH));
  const std::string Source = highC(Image, {Text});
  ASSERT_NE(Source.find("catch (...)"), std::string::npos) << Source;
  ASSERT_EQ(Source.find("unknown value"), std::string::npos) << Source;
  runCleanupFrameSource(Source);
}

TEST(AAPCS64CallContract, CleanupFrameAddressesAlsoSurviveInSavedRegisters) {
  const auto Call = [](va_t At, va_t Target) {
    return 0x94000000u |
           (static_cast<uint32_t>((Target - At) / 4) & 0x3FFFFFFu);
  };
  for (bool FrameAddress : {true, false}) {
    BinaryImage Image = makeImage(
        {{Text,
          {0xA9BD7BFDu, SetFrame, 0xF9000BE0u,       // local = x0
           0xF90013FAu,                              // save x26 at sp+32
           FrameAddress ? 0x910043BAu : 0xAA0203FAu, // x26=fp+16 or x2
           0xB4000061u, Call(Text + 24, Plt), 0x14000002u, Call(Text + 32, Plt),
           0xF9400BE0u, 0xF94013FAu, 0xA8C37BFDu, Ret, 0xAA0003F3u,
           0xF9400340u, // pad: x0 = *x26
           Call(Text + 60, Plt + 16), 0xAA1303E0u, Call(Text + 68, Plt + 32)}},
         {Plt, pltEntry(Plt, Got)},
         {Plt + 16, pltEntry(Plt + 16, Got + 8)},
         {Plt + 32, pltEntry(Plt + 32, Got + 16)}},
        {{Text, "protected_value"}}, {"getchar", "putchar", "_Unwind_Resume"});
    ExceptionFunction EH;
    EH.CodeRange = {Text, Text + 72};
    EH.Encoding = ExceptionEncoding::DwarfFDE;
    EH.ParseStatus = ExceptionParseStatus::Complete;
    EH.Personality = ExceptionPersonality::GxxPersonalityV0;
    EH.Itanium.emplace();
    EH.Itanium->IsCallSiteAddressForm = true;
    ItaniumCallSite Site;
    Site.GuardedRange = {Text + 20, Text + 52};
    Site.LandingPadVA = Text + 52;
    EH.Itanium->CallSites.push_back(Site);
    Image.ExceptionMetadata.Functions.push_back(std::move(EH));
    const std::string Source = highC(Image, {Text});
    ASSERT_NE(Source.find("catch (...)"), std::string::npos) << Source;
    if (!FrameAddress) {
      // An arbitrary saved pointer is not proved to be the frame, even if
      // the very same register carried a frame address in the previous run:
      // the pad reads through what the register held at the call that threw,
      // the third parameter, as the unwinder restores it.
      EXPECT_EQ(Source.find("incoming register has no definition"),
                std::string::npos)
          << Source;
      EXPECT_EQ(Source.find("unknown register"), std::string::npos) << Source;
    }
    ASSERT_EQ(Source.find("unknown value"), std::string::npos) << Source;
    runCleanupFrameSource(Source, FrameAddress);
  }
}

TEST(AAPCS64CallContract, RegisterArgumentsSurviveAddressStores) {
  constexpr va_t Callee = Text + 0x80;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 28)) / 4);
  const BinaryImage Image =
      makeImage({{Text,
                  {PushFrame, SetFrame, 0xAA0103E3u, // mov x3, x1
                   0xD28002E1u, 0xD2800002u,         // x1 = 23; x2 = 0
                   0xF8226803u,                      // str x3, [x0, x2]
                   0xD28000E0u, Call, PopFrame, Ret}},
                 {Callee, {0x8B010000u, Ret}}},
                {{Text, "store_then_call"}, {Callee, "sum_words"}}, {});
  const std::string Source = highC(Image, {Text, Callee});
  ASSERT_EQ(Source.find("unknown value"), std::string::npos) << Source;
#if defined(__aarch64__)
  source_call_execution_test::compileAndRun(Source + R"C(
int main(void) {
  uint64_t stored = 0;
  if ((uint64_t)store_then_call(&stored, 123) != 30 || stored != 123)
    return 1;
  return 0;
}
)C");
#endif
}

TEST(AAPCS64CallContract, ArgumentSetupSurvivesMoreThanOnePredecessor) {
  constexpr va_t Callee = Text + 0x80;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 40)) / 4);
  const BinaryImage Image =
      makeImage({{Text,
                  {PushFrame, SetFrame, 0xAA0203E0u, // mov x0, x2
                   0xB4000063u,                      // cbz x3, +12
                   0xD28000E1u, 0x14000002u,         // x1 = 7; b +8
                   0xD2800161u,                      // x1 = 11
                   0xB4000044u,                      // cbz x4, +8
                   0xD28001A1u,                      // x1 = 13
                   0x14000001u, Call, PopFrame, Ret}},
                 {Callee, {0x8B010000u, Ret}}},
                {{Text, "split_setup"}, {Callee, "sum_words"}}, {});
  const std::string Source = highC(Image, {Text, Callee});
  ASSERT_EQ(Source.find("unknown value"), std::string::npos) << Source;
  source_call_execution_test::compileAndRun(Source + R"C(
int main(void) {
  for (unsigned a = 0; a != 2; ++a)
    for (unsigned b = 0; b != 2; ++b)
      if ((uint64_t)split_setup(2, 3, 101, a, b) !=
          101 + (b ? 13 : a ? 7 : 11))
        return 1;
  return 0;
}

)C");
}

TEST(AAPCS64CallContract, IndirectCallKeepsSetupBeforeDispatchBranch) {
  constexpr va_t Callee = Text + 0x80;
  const std::vector<uint32_t> Code{PushFrame,
                                   SetFrame,
                                   0xAA0003E8u, // mov x8,x0 (callback)
                                   0xAA0103E0u, // mov x0,x1
                                   0xAA0203E1u, // mov x1,x2
                                   0xAA0303E2u, // mov x2,x3
                                   0xB4000064u, // cbz x4,indirect
                                   0x94000000u | ((Callee - (Text + 28)) / 4),
                                   0x14000002u, // b done
                                   blr(8),
                                   PopFrame,
                                   Ret};
  const BinaryImage Image =
      makeImage({{Text, Code}, {Callee, {0x8B010000u, 0x8B020000u, Ret}}},
                {{Text, "dispatch_sum"}, {Callee, "sum_three"}}, {});
  llvm::LLVMContext Context;
  const auto Result = run(Image, Context, {Text, Callee});
  ASSERT_TRUE(Result.Success) << Result.Error;
  bool Found = false;
  for (const auto &Function : Result.MedFuncs)
    if (Function.Entry == Text)
      for (const auto &Call : Function.CallInfos)
        if (Call.IsIndirect) {
          Found = true;
          EXPECT_EQ(Call.Args.size(), 3u);
        }
  ASSERT_TRUE(Found);
  const std::string Source = highC(Image, {Text, Callee});
  source_call_execution_test::compileAndRun(Source + R"C(
uint64_t callback_sum(uint64_t a, uint64_t b, uint64_t c) {
  return a + b + c + 17;
}
int main(void) {
  for (uint64_t n = 0; n != 8; ++n) {
    if ((uint64_t)dispatch_sum((void *)(uintptr_t)&callback_sum, n, 7, 101, 0) !=
        n + 7 + 101 + 17) return 1;
    if ((uint64_t)dispatch_sum((void *)(uintptr_t)&callback_sum, n, 7, 101, 1) !=
        n + 7 + 101) return 2;
  }
  return 0;
}
)C");
}

TEST(AAPCS64CallContract, SplitIndirectSetupStopsAtClobbersAndAmbiguousEdges) {
  for (Arch Architecture : {Arch::AArch64, Arch::X64}) {
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF}) {
      SCOPED_TRACE(unsigned(Architecture));
      SCOPED_TRACE(unsigned(Format));
      const auto Registers = getTargetRegInfo(Architecture)
                                 .integerArgumentLayout(Format)
                                 .Registers;
      for (unsigned Boundary = 0; Boundary != 5; ++Boundary)
        for (bool Reverse : {false, true}) {
          SCOPED_TRACE(Boundary);
          SCOPED_TRACE(Reverse);
          MedFunc Function;
          Function.Entry = Text;
          Function.Name = "split_indirect";
          Function.Blocks.resize(3);
          for (int I = 0; I != 3; ++I) {
            Function.Blocks[I].Id = I;
            Function.Blocks[I].StartAddr = Text + I * 16;
            Function.Blocks[I].EndAddr = Text + (I + 1) * 16;
            if (I)
              Function.Blocks[I].Preds = {I - 1};
            if (I != 2)
              Function.Blocks[I].Succs = {I + 1};
          }
          auto Set = [&](unsigned Index, uint64_t Value, int Version = 1) {
            MedOp Op;
            Op.Opcode = NdOp::COPY;
            Op.Output.Kind = MedVar::Reg;
            Op.Output.Id = Index + 1;
            Op.Output.SSAVer = Version;
            Op.Output.RegOff = Registers[Index];
            Op.Output.Size = 8;
            Op.Output.TheArch = Architecture;
            Op.addInput(MedVar::makeConst(Value, 8));
            return Op;
          };
          Function.Blocks[0].Ops = {Set(0, 11), Set(1, 22), Set(2, 33)};
          if (Boundary == 1 || Boundary == 2) {
            MedOp Call;
            Call.Opcode = NdOp::CALL;
            Call.Addr = Text + 16;
            Call.addInput(MedVar::makeConst(Plt, 8));
            Function.Blocks[1].Ops.push_back(Call);
            if (Boundary == 2)
              Function.Blocks[1].Ops.push_back(Set(0, 44, 2));
          } else if (Boundary == 3) {
            Function.Blocks[2].ExceptionalPreds = {{0, Text + 32}};
          } else if (Boundary == 4) {
            Function.Blocks[2].Preds = {0, 1};
            Function.Blocks[1].Preds.clear();
          }
          MedOp Indirect;
          Indirect.Opcode = NdOp::INDIR_CALL;
          Indirect.Addr = Text + 32;
          MedVar Target = Set(0, 0).Output;
          Target.Kind = MedVar::Temp;
          Target.Id = 20;
          Target.RegOff = 0;
          Indirect.addInput(Target);
          Function.Blocks[2].Ops.push_back(Indirect);
          if (Reverse)
            std::reverse(Function.Blocks.begin(), Function.Blocks.end());
          BinaryImage Image;
          Image.Arch = Architecture;
          Image.Format = Format;
          Image.Bits = Bitness::Bits64;
          recoverCallAbi(Function, Architecture, {}, &Image);
          const auto Call = llvm::find_if(
              Function.CallInfos, [](const auto &C) { return C.IsIndirect; });
          ASSERT_NE(Call, Function.CallInfos.end());
          ASSERT_EQ(Call->Args.size(), Boundary == 0   ? 3u
                                       : Boundary == 2 ? 1u
                                                       : 0u);
          for (size_t I = 0; I != Call->Args.size(); ++I) {
            ASSERT_TRUE(Call->Args[I].isConst());
            EXPECT_EQ(Call->Args[I].ConstVal,
                      Boundary == 2 ? 44u : 11u * (I + 1));
          }
        }
    }
  }
}

TEST(AAPCS64CallContract, SelectedLLVMCallsKeepBothProvenReturnWords) {
  constexpr va_t Callee = Text + 0x40;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 8)) / 4);
  const BinaryImage Image = makeImage(
      {{Text, {PushFrame, SetFrame, Call, 0xCA010000u, PopFrame, Ret}},
       {Callee, {0xD37DF001u, 0x91001C00u, Ret}}},
      {{Text, "pair_caller"}, {Callee, "omitted_pair"}}, {});
  PipelineAnalysisCache Cache;
  for (const auto &Entries :
       {std::set<va_t>{Text}, std::set<va_t>{Text, Callee},
        std::set<va_t>{Text}}) {
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = Entries;
    Options.AnalysisCache = &Cache;
    Options.LiftMode = Options.SourceProjection = true;
    Options.NoOpt = true;
    const auto Result = Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_TRUE(Result.LlvmModule);
    std::string IR;
    llvm::raw_string_ostream Out(IR);
    Result.LlvmModule->print(Out, nullptr);
    bool SawPair = false;
    for (const auto &Function : *Result.LlvmModule)
      for (const auto &Block : Function)
        for (const auto &Instruction : Block)
          if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Instruction);
              Call && Call->getCalledFunction()) {
            auto Address =
                rewrite_source::getOriginalVA(*Call->getCalledFunction());
            ASSERT_TRUE(static_cast<bool>(Address));
            if (*Address && **Address == Callee) {
              EXPECT_EQ(Result.LlvmModule->getDataLayout().getTypeAllocSize(
                            Call->getType()),
                        16u)
                  << IR;
              SawPair = true;
            }
          }
    EXPECT_TRUE(SawPair) << IR;
  }
}

TEST(AAPCS64CallContract, ConstantReturnPhisKeepBothFieldsAcrossBranches) {
  constexpr va_t Callee = Text + 0x40;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 8)) / 4);
  auto Image = makeImage(
      {{Text, {PushFrame, SetFrame, Call, 0xCA010000u, PopFrame, Ret}},
       {Callee,
        {0xB40000C0u, // cbz x0, zero
         0xD28000E0u, // mov x0, #7
         0xF2E24000u, // movk x0, #0x1200, lsl #48
         0xD2800161u, // mov x1, #11
         0xF2E68001u, // movk x1, #0x3400, lsl #48
         0x14000003u, // b join
         0xD28001A0u, // zero: mov x0, #13
         0xD2800001u, // mov x1, #0
         0x7100143Fu, // join: cmp w1, #5 (a low view of the returned x1)
         0x54000049u, // b.ls exit
         0x91000400u, // add x0, x0, #1
         Ret}}},
      {{Text, "read_branch_pair"}, {Callee, "branch_pair"}}, {});
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
    Image.Format = Format;
    SCOPED_TRACE(static_cast<int>(Format));
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      PipelineAnalysisCache Cache;
      for (const auto &Entries :
           {std::set<va_t>{Text}, std::set<va_t>{Text, Callee},
            std::set<va_t>{Text}}) {
        SCOPED_TRACE(Entries.size());
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = Entries;
        Options.AnalysisCache = &Cache;
        Options.LiftMode = Options.SourceProjection = LLVM;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        bool Pair = false;
        for (const auto &Function : Result.MedFuncs)
          if (Function.Entry == Text)
            for (const auto &Block : Function.Blocks)
              for (const auto &Op : Block.Ops)
                if (Op.Opcode == NdOp::CALL && Op.NumInputs &&
                    Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal == Callee)
                  Pair = Op.Output.Kind == MedVar::Temp && Op.Output.Size == 16;
        ASSERT_TRUE(Pair);
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        ASSERT_TRUE(LLVM
                        ? LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                              nullptr, &Image)
                        : HighCEmitter().emit(Result.HighFuncs, Out, COptions));
        if (Entries.size() == 1)
          Source += R"c(
__typeof__(branch_pair(0)) branch_pair(uint64_t x) {
  __typeof__(branch_pair(0)) result;
  const uint64_t words[] = {x ? 0x1200000000000008ULL : 13,
                           x ? 0x340000000000000BULL : 0};
  _Static_assert(sizeof(result) == sizeof(words), "complete returned pair");
  __builtin_memcpy(&result, words, sizeof(words));
  return result;
}
)c";
        Source += R"c(
int main(void) {
  const uint64_t inputs[] = {0, 1, 7, 0xFFFFFFFFFFFFFFFFULL};
  for (unsigned i = 0; i != sizeof(inputs) / sizeof(inputs[0]); ++i)
    if ((uint64_t)read_branch_pair(inputs[i]) !=
        (inputs[i] ? 0x2600000000000003ULL : 13))
      return 1;
  return 0;
}
)c";
        for (const char *Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(Source, {Level});
      }
    }
  }
}

TEST(AAPCS64CallContract, SharedAggregateReturnKeepsBothFields) {
  constexpr va_t Callee = Text + 0x40;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 8)) / 4);
  for (const uint32_t Second : {0u, 42u}) {
    SCOPED_TRACE(Second);
    auto Image = makeImage(
        {{Text, {PushFrame, SetFrame, Call, 0xCA010000u, PopFrame, Ret}},
         {Callee,
          {0xB4000180u, // cbz x0, zero
           0x360800A0u, // tbz w0, #1, second
           0xD1000400u, // first: sub x0, x0, #1
           0xB4000120u, // cbz x0, zero
           0x37100040u, // tbnz w0, #2, second
           0x17FFFFFDu, // b first
           0xD1000400u, // second: sub x0, x0, #1
           0xB40000A0u, // cbz x0, zero
           0x3617FF40u, // tbz w0, #2, first
           0xD28000E0u, // mov x0, #7
           0xD2800161u, // mov x1, #11
           Ret,
           0xD2800000u,                 // zero: mov x0, #0
           0xD2800001u | (Second << 5), // mov x1, second field
           Ret}}},
        {{Text, "read_zero_pair"}, {Callee, "zero_pair"}}, {});
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      Image.Format = Format;
      SCOPED_TRACE(static_cast<int>(Format));
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = {Text, Callee};
        Options.LiftMode = Options.SourceProjection = LLVM;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        ASSERT_TRUE(LLVM
                        ? LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                              nullptr, &Image)
                        : HighCEmitter().emit(Result.HighFuncs, Out, COptions));
        Source += "\n#define SHARED_SECOND " + std::to_string(Second) + "\n";
        Source += R"c(
int main(void) {
  const uint64_t inputs[] = {0, 1, 2, 5, 6, 7, 15};
  for (unsigned i = 0; i != sizeof(inputs) / sizeof(inputs[0]); ++i)
    if ((uint64_t)read_zero_pair(inputs[i]) !=
        (inputs[i] >= 5 ? 12 : SHARED_SECOND))
      return 1;
  return 0;
}
)c";
        for (const char *Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(Source, {Level});
      }
    }
  }
}

TEST(AAPCS64CallContract, ReturnFieldsConsumedThroughPhisStayObserved) {
  constexpr va_t Callee = Text + 0x40;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 12)) / 4);
  for (bool ConsumeSecond : {true, false}) {
    SCOPED_TRACE(ConsumeSecond);
    auto Image = makeImage(
        {{Text,
          {PushFrame, SetFrame,
           0xB4000060u, // cbz x0, literal
           Call,
           0x14000003u,                               // b join
           0xD28001A0u,                               // literal: mov x0, #13
           0xD2800221u,                               // mov x1, #17
           ConsumeSecond ? 0xCA010000u : 0xAA0003E0u, // join: xor or copy x0
           PopFrame, Ret}},
         {Callee, {0xD37DF001u, 0x91001C00u, Ret}}},
        {{Text, "joined_pair"}, {Callee, "phi_pair"}}, {});
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      Image.Format = Format;
      SCOPED_TRACE(static_cast<int>(Format));
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        PipelineAnalysisCache Cache;
        for (const auto &Entries :
             {std::set<va_t>{Text}, std::set<va_t>{Text, Callee},
              std::set<va_t>{Text}}) {
          // A selected body can independently prove its return record. The
          // unread-PHI case checks only the caller's observation inference.
          if (!ConsumeSecond && Entries.size() != 1)
            continue;
          SCOPED_TRACE(Entries.size());
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = Entries;
          Options.AnalysisCache = &Cache;
          Options.LiftMode = Options.SourceProjection = LLVM;
          const auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          bool Pair = false;
          for (const auto &Function : Result.MedFuncs)
            if (Function.Entry == Text)
              for (const auto &Block : Function.Blocks)
                for (const auto &Op : Block.Ops)
                  if (Op.Opcode == NdOp::CALL && Op.NumInputs &&
                      Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal == Callee)
                    Pair =
                        Op.Output.Kind == MedVar::Temp && Op.Output.Size == 16;
          ASSERT_EQ(Pair, ConsumeSecond);
          if (!ConsumeSecond)
            continue;
          std::string Source;
          llvm::raw_string_ostream Out(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          ASSERT_TRUE(
              LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                         nullptr, &Image)
                   : HighCEmitter().emit(Result.HighFuncs, Out, COptions));
          if (Entries.size() == 1)
            Source += R"c(
__typeof__(phi_pair(0)) phi_pair(uint64_t x) {
  __typeof__(phi_pair(0)) result;
  const uint64_t words[] = {x + 7, x << 3};
  _Static_assert(sizeof(result) == sizeof(words), "complete returned pair");
  __builtin_memcpy(&result, words, sizeof(words));
  return result;
}
)c";
          Source += R"c(
int main(void) {
  const uint64_t values[] = {0, 1, 7, 0x123456789ABCDEF0ULL, UINT64_MAX};
  for (unsigned i = 0; i != sizeof(values) / sizeof(values[0]); ++i) {
    const uint64_t x = values[i];
    if ((uint64_t)joined_pair(x) != (x ? ((x + 7) ^ (x << 3)) : (13 ^ 17)))
      return 1;
  }
  return 0;
}
)c";
          for (const char *Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(Source, {Level});
        }
      }
    }
  }
}

TEST(AAPCS64CallContract, FloatingReturnFieldsConsumedThroughPhisStayObserved) {
  constexpr va_t Callee = Text + 0x40;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 12)) / 4);
  auto Image =
      makeImage({{Text,
                  {PushFrame, SetFrame, 0xB4000060u, Call, 0x14000003u,
                   0x1E6E1000u, // literal: fmov d0, #1.0
                   0x1E601001u, // fmov d1, #2.0
                   0x1E612800u, // join: fadd d0, d0, d1
                   0x9E790000u, // fcvtzu x0, d0
                   PopFrame, Ret}},
                 {Callee,
                  {0x9E630000u, // ucvtf d0, x0
                   0x1E602801u, // fadd d1, d0, d0
                   Ret}}},
                {{Text, "joined_fp_pair"}, {Callee, "phi_fp_pair"}}, {});
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
    Image.Format = Format;
    SCOPED_TRACE(static_cast<int>(Format));
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      for (const auto &Entries :
           {std::set<va_t>{Text}, std::set<va_t>{Text, Callee}}) {
        SCOPED_TRACE(Entries.size());
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = Entries;
        Options.LiftMode = Options.SourceProjection = LLVM;
        const auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        ASSERT_TRUE(LLVM
                        ? LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                              nullptr, &Image)
                        : HighCEmitter().emit(Result.HighFuncs, Out, COptions));
        if (Entries.size() == 1) {
          Source += std::string("\n#define FP_PAIR_INPUT ") +
                    (LLVM ? "uint64_t\n" : "int64_t\n");
          Source += R"c(
__typeof__(phi_fp_pair(0)) phi_fp_pair(FP_PAIR_INPUT x) {
  __typeof__(phi_fp_pair(0)) result;
  const double words[] = {(double)(uint64_t)x, (double)(uint64_t)x * 2.0};
  _Static_assert(sizeof(result) == sizeof(words), "complete floating pair");
  __builtin_memcpy(&result, words, sizeof(words));
  return result;
}
)c";
        }
        Source += R"c(
int main(void) {
  for (uint64_t x = 0; x != 32; ++x)
    if ((uint64_t)joined_fp_pair(x) != (x ? x * 3 : 3)) return 1;
  return 0;
}
)c";
        for (const char *Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(Source, {Level});
      }
    }
  }
}

TEST(AAPCS64CallContract, OmittedReturnWordsRequireEveryReturnToDefineThem) {
  constexpr va_t Callee = Text + 0x40;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 8)) / 4);
  // x1 is defined on only one return path. Reading it at the caller cannot
  // make the missing value into a second field, cold or after cache warmup.
  BinaryImage Image = makeImage(
      {{Text, {PushFrame, SetFrame, Call, 0xCA010000u, PopFrame, Ret}},
       {Callee, {0xB4000060u, 0xD28000E1u, Ret, Ret}}},
      {{Text, "partial_pair_caller"}, {Callee, "partial_pair"}}, {});
  PipelineAnalysisCache Cache;
  for (const auto &Entries :
       {std::set<va_t>{Text}, std::set<va_t>{Text, Callee},
        std::set<va_t>{Text}}) {
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = Entries;
    Options.AnalysisCache = &Cache;
    const auto Result = Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    for (const auto &Function : Result.MedFuncs)
      if (Function.Entry == Text)
        for (const auto &Block : Function.Blocks)
          for (const auto &Op : Block.Ops)
            if (Op.Opcode == NdOp::CALL && Op.NumInputs &&
                Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal == Callee)
              EXPECT_NE(Op.Output.Size, 16);
  }
}

TEST(AAPCS64CallContract, AggregateFieldsIncludeTheExplicitCallResult) {
  constexpr va_t Pair = Text + 0x40, Leaf = Text + 0x80;
  const uint32_t CallPair = 0x94000000u | ((Pair - (Text + 8)) / 4);
  const uint32_t CallLeaf = 0x94000000u | ((Leaf - (Pair + 8)) / 4);
  auto Image = makeImage(
      {{Text, {PushFrame, SetFrame, CallPair, 0xCA010000u, PopFrame, Ret}},
       {Pair, {PushFrame, SetFrame, CallLeaf, 0xD2800161u, PopFrame, Ret}},
       {Leaf, {0xD28000E0u, Ret}}},
      {{Text, "read_pair_with_call"},
       {Pair, "pair_with_call"},
       {Leaf, "first_field"}},
      {});
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
    Image.Format = Format;
    SCOPED_TRACE(static_cast<int>(Format));
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      PipelineAnalysisCache Cache;
      for (const auto &Entries :
           {std::set<va_t>{Text}, std::set<va_t>{Text, Pair, Leaf},
            std::set<va_t>{Text}}) {
        SCOPED_TRACE(Entries.size());
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = Entries;
        Options.AnalysisCache = &Cache;
        Options.LiftMode = Options.SourceProjection = LLVM;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        for (const auto &Function : Result.MedFuncs)
          if (Function.Entry == Text)
            for (const auto &Block : Function.Blocks)
              for (const auto &Op : Block.Ops)
                if (Op.Opcode == NdOp::CALL && Op.NumInputs &&
                    Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal == Pair)
                  EXPECT_EQ(Op.Output.Size, 16);
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        ASSERT_TRUE(LLVM
                        ? LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                              nullptr, &Image)
                        : HighCEmitter().emit(Result.HighFuncs, Out, COptions));
        if (Entries.size() == 1)
          Source += R"c(
__typeof__(pair_with_call()) pair_with_call(void) {
  __typeof__(pair_with_call()) result;
  _Static_assert(sizeof(result) == 16, "complete returned pair");
  const uint64_t fields[2] = {7, 11};
  __builtin_memcpy(&result, fields, sizeof(fields));
  return result;
}
)c";
        Source += "\nint main(void) { return read_pair_with_call() != 12; }\n";
        for (const char *Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(Source, {Level});
      }
    }
  }
}

TEST(AAPCS64CallContract, SelectedFloatingRecordsKeepEveryObservedField) {
  constexpr va_t Callee = Text + 0x60;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 8)) / 4);
  for (bool FirstRead : {false, true}) {
    SCOPED_TRACE(FirstRead);
    std::vector<uint32_t> Words{PushFrame, SetFrame, Call};
    if (FirstRead)
      Words.push_back(0x1E212800u); // fadd s0, s0, s1
    Words.push_back(FirstRead ? 0x1E260000u : 0x1E260020u);
    Words.insert(Words.end(), {PopFrame, Ret});
    auto Image =
        makeImage({{Text, Words}, {Callee, {0x1E211000u, 0x1E229001u, Ret}}},
                  {{Text, "read_hfa"}, {Callee, "omitted_hfa"}}, {});
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(Format));
      Image.Format = Format;
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        PipelineAnalysisCache Cache;
        for (const auto &Entries :
             {std::set<va_t>{Text}, std::set<va_t>{Text, Callee},
              std::set<va_t>{Text}}) {
          SCOPED_TRACE(Entries.size());
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = Entries;
          Options.AnalysisCache = &Cache;
          Options.LiftMode = Options.SourceProjection = LLVM;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Out(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          ASSERT_TRUE(
              LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                         nullptr, &Image)
                   : HighCEmitter().emit(Result.HighFuncs, Out, COptions));
          ASSERT_EQ(Source.find("no recovered semantics"), std::string::npos)
              << Source;
          if (Entries.size() == 1)
            Source += R"C(
#include <string.h>
__typeof__(omitted_hfa()) omitted_hfa(void) {
  __typeof__(omitted_hfa()) result;
  float fields[2] = {3.0f, 5.0f};
  _Static_assert(sizeof result == sizeof fields, "HFA field extent");
  memcpy(&result, fields, sizeof fields);
  return result;
}


)C";
          Source += "\nint main(void) { return (uint32_t)read_hfa() != " +
                    std::to_string(FirstRead ? 0x41000000u : 0x40a00000u) +
                    "u; }\n";
          for (const char *Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(Source, {Level});
        }
      }
    }
  }
}

TEST(AAPCS64CallContract, FloatingRecordFieldsNeedDefinitionsOnEveryReturn) {
  constexpr va_t Callee = Text + 0x60;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 8)) / 4);
  // The first arm returns without defining S1. Reading that register after
  // the call cannot authenticate the proposed second field.
  const auto Image = makeImage(
      {{Text, {PushFrame, SetFrame, Call, 0x1E260020u, PopFrame, Ret}},
       {Callee, {0x34000040u, 0x1E229001u, 0x1E211000u, Ret}}},
      {{Text, "read_partial_hfa"}, {Callee, "partial_hfa"}}, {});
  PipelineAnalysisCache Cache;
  for (const auto &Entries :
       {std::set<va_t>{Text}, std::set<va_t>{Text, Callee},
        std::set<va_t>{Text}}) {
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = Entries;
    Options.AnalysisCache = &Cache;
    const auto Result = Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    bool Checked = false;
    for (const auto &Function : Result.MedFuncs)
      if (Function.Entry == Text)
        for (const auto &Block : Function.Blocks)
          for (const auto &Op : Block.Ops)
            if (Op.Opcode == NdOp::CALL && Op.NumInputs &&
                Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal == Callee) {
              EXPECT_FALSE(Op.RegisterReturnFields);
              Checked = true;
            }
    EXPECT_TRUE(Checked);
  }
}

TEST(AAPCS64CallContract, FloatingRecordCallsKeepScalarArgumentWidths) {
  constexpr va_t Callee = Text + 0x60;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 16)) / 4);
  // Both an integer and a float parameter participate in the returned pair.
  // An old-style C declaration promotes the float to double and changes S0.
  auto Image =
      makeImage({{Text,
                  {PushFrame, SetFrame, 0x528000E0u, 0x1E229000u, Call,
                   0x1E212800u, 0x1E260000u, PopFrame, Ret}},
                 {Callee, {0x1E204001u, 0x1E220000u, Ret}}},
                {{Text, "read_parameter_hfa"}, {Callee, "parameter_hfa"}}, {});
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
    Image.Format = Format;
    SCOPED_TRACE(static_cast<int>(Format));
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      PipelineAnalysisCache Cache;
      for (const auto &Entries :
           {std::set<va_t>{Text}, std::set<va_t>{Text, Callee},
            std::set<va_t>{Text}}) {
        SCOPED_TRACE(Entries.size());
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = Entries;
        Options.AnalysisCache = &Cache;
        Options.LiftMode = Options.SourceProjection = LLVM;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        ASSERT_TRUE(LLVM
                        ? LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                              nullptr, &Image)
                        : HighCEmitter().emit(Result.HighFuncs, Out, COptions));
        if (Entries.size() == 1) {
          // LLVM integers carry no signedness; HighC's recovered word is
          // signed. Both prototypes pass the same complete GP register.
          Source += LLVM ? "\ntypedef uint64_t hfa_word;\n"
                         : "\ntypedef int64_t hfa_word;\n";
          Source += R"c(
__typeof__(parameter_hfa(0, 0.0f)) parameter_hfa(hfa_word integer, float value) {
  __typeof__(parameter_hfa(0, 0.0f)) result;
  float fields[2] = {(float)(int32_t)integer, value};
  __builtin_memcpy(&result, fields, sizeof(fields));
  return result;
}
)c";
        }
        Source += "\nint main(void) { return (uint32_t)read_parameter_hfa() != "
                  "UINT32_C(0x41400000); }\n";
        for (const char *Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(Source, {Level});
      }
    }
  }
}

TEST(AAPCS64CallContract, MissingFixedFloatingInputsKeepTheirPositions) {
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  constexpr va_t Callee = Text + 0x40;
  for (unsigned Mode : {0, 1, 2, 3, 4, 5, 6, 7}) {
    SCOPED_TRACE(Mode);
    const bool HasResultPointer = Mode >= 4;
    const unsigned EntryMode = Mode % 4;
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Format = BinaryFormat::ELF;
    MedFunc F;
    F.Entry = Text;
    F.CC = CallingConv::ARM_AAPCS;
    F.Blocks.emplace_back();
    F.Blocks.front().Id = 0;
    F.Blocks.front().StartAddr = Text;
    F.Blocks.front().EndAddr = Text + 16;
    auto Call = [](va_t Target) {
      MedOp Op;
      Op.Opcode = NdOp::CALL;
      Op.addInput(MedVar::makeConst(Target, 8));
      return Op;
    };
    if (EntryMode == 1)
      F.Blocks.front().Ops.push_back(Call(Text + 0x80));
    if (EntryMode >= 2) {
      F.Blocks.emplace_back();
      F.Blocks.back().Id = 1;
      F.Blocks.back().StartAddr = Text + 32;
      F.Blocks.back().EndAddr = Text + 48;
      if (EntryMode == 2)
        F.ModuleAnalysisRoots.insert(Text + 32);
      else
        F.Blocks.back().ExceptionalPreds.emplace_back();
    }
    F.Blocks.back().Ops.push_back(Call(Callee));
    std::map<va_t, int> Integers{{Callee, 0}}, Total = Integers;
    const std::map<va_t, int> Floating{{Callee, 2}};
    const std::map<va_t, bool> Results{{Callee, HasResultPointer}};
    const std::map<va_t, std::vector<uint64_t>> Registers{
        {Callee, {TRI.FPParamRegs[0], TRI.FPParamRegs[1]}}};
    const std::map<va_t, std::map<uint64_t, uint16_t>> Widths{
        {Callee, {{TRI.FPParamRegs[0], 4}, {TRI.FPParamRegs[1], 8}}}};
    recoverCallAbi(F, Image.Arch, {}, &Image, &Integers, &Total, &Floating,
                   nullptr, &Registers, &Results, nullptr, nullptr, nullptr,
                   nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                   &Widths);
    ASSERT_FALSE(F.CallInfos.empty());
    const auto &C = F.CallInfos.back();
    ASSERT_EQ(C.Args.size(), HasResultPointer ? 3u : 2u);
    EXPECT_EQ(C.IntegerRegisterArgCount, 0);
    EXPECT_EQ(C.FloatingRegisterArgCount, 2);
    EXPECT_EQ(C.ArgReadBytes, HasResultPointer
                                  ? (std::vector<uint16_t>{4, 8, 0})
                                  : (std::vector<uint16_t>{4, 8}));
    for (size_t I = 0; I < 2; ++I)
      EXPECT_EQ(C.Args[I].Kind,
                EntryMode == 0 ? MedVar::Param : MedVar::Unspecified);
    if (HasResultPointer)
      EXPECT_EQ(C.Args.back().Size, 8);
    if (EntryMode)
      EXPECT_TRUE(F.Params.empty());
  }
}

TEST(AAPCS64CallContract, FloatingInputsCrossJoinsOnlyWithOneReachingValue) {
  constexpr va_t Callee = Text + 0x100;
  for (auto TheArch : {Arch::AArch64, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(TheArch));
    const auto &TRI = getTargetRegInfo(TheArch);
    for (unsigned Mode = 0; Mode < 9; ++Mode) {
      SCOPED_TRACE(Mode);
      BinaryImage Image;
      Image.Arch = TheArch;
      Image.Format = BinaryFormat::ELF;
      MedFunc F;
      F.Entry = Text;
      F.CC = TheArch == Arch::AArch64 ? CallingConv::ARM_AAPCS
                                      : CallingConv::SysV_AMD64;
      for (int I = 0; I < 4; ++I) {
        auto &B = F.Blocks.emplace_back();
        B.Id = I;
        B.StartAddr = Text + I * 16;
        B.EndAddr = B.StartAddr + 16;
      }
      auto Edge = [&](int From, int To) {
        F.Blocks[From].Succs.push_back(To);
        F.Blocks[To].Preds.push_back(From);
      };
      Edge(0, 1);
      Edge(0, 2);
      Edge(1, 3);
      Edge(2, 3);
      auto Call = [](va_t Target) {
        MedOp Op;
        Op.Opcode = NdOp::CALL;
        Op.addInput(MedVar::makeConst(Target, 8));
        return Op;
      };
      MedVar Value;
      Value.Kind = MedVar::Reg;
      Value.TheArch = Image.Arch;
      Value.RegOff = TRI.FPParamRegs[0];
      Value.Id = 100;
      Value.SSAVer = 1;
      Value.Size = 4;
      MedOp Write;
      Write.Opcode = NdOp::COPY;
      Write.Output = Value;
      Write.addInput(MedVar::makeConst(0x40A00000, 4));
      F.Blocks[0].Ops.push_back(Write);
      if (Mode == 1) {
        // A shared upstream PHI, as well as an instruction, is one value.
        F.Blocks[0].Succs = {1};
        F.Blocks[2].Preds.clear();
        Edge(1, 2);
        auto &Phi = F.Blocks[1].Phis.emplace_back();
        Phi.Args.push_back({0, Value});
        ++Value.SSAVer;
        Phi.Output = Value;
      } else if (Mode == 2) {
        Write.Output.SSAVer = 2;
        F.Blocks[2].Ops.push_back(Write);
      } else if (Mode == 3) {
        F.Blocks[2].Ops.push_back(Call(Text + 0x200));
      } else if (Mode == 4) {
        F.Blocks[2].ExceptionalPreds.emplace_back();
      } else if (Mode == 5) {
        F.ModuleAnalysisRoots.insert(F.Blocks[2].StartAddr);
      } else if (Mode == 8) {
        // A previous iteration's call clobbers the next iteration's input.
        Edge(3, 3);
      } else if (Mode >= 6) {
        // A non-writing loop keeps its input. A call in that loop does not.
        Edge(2, 2);
        if (Mode == 7)
          F.Blocks[2].Ops.push_back(Call(Text + 0x200));
      }
      F.Blocks[3].Ops.push_back(Call(Callee));
      std::map<va_t, int> Integers{{Callee, 0}}, Total = Integers;
      const std::map<va_t, int> Floating{{Callee, 1}};
      const std::map<va_t, std::vector<uint64_t>> Registers{
          {Callee, {TRI.FPParamRegs[0]}}};
      const std::map<va_t, std::map<uint64_t, uint16_t>> Widths{
          {Callee, {{TRI.FPParamRegs[0], 4}}}};
      recoverCallAbi(F, Image.Arch, {}, &Image, &Integers, &Total, &Floating,
                     nullptr, &Registers, nullptr, nullptr, nullptr, nullptr,
                     nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                     &Widths);
      ASSERT_FALSE(F.CallInfos.empty());
      const auto &Info = F.CallInfos.back();
      ASSERT_EQ(Info.Args.size(), 1u);
      if (Mode <= 1 || Mode == 6) {
        EXPECT_EQ(Info.Args.front(), Value);
        EXPECT_EQ(Info.Args.front().Size, 4);
      } else {
        EXPECT_EQ(Info.Args.front().Kind, MedVar::Unspecified);
      }
    }
  }
}

TEST(AAPCS64CallContract, FloatingPhiKeepsTheCompleteRegisterView) {
  constexpr va_t Callee = Text + 0x100;
  for (auto TheArch : {Arch::AArch64, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(TheArch));
    const auto &TRI = getTargetRegInfo(TheArch);
    for (bool Direct : {false, true})
      for (bool Known : {false, true}) {
        // Upstream recovery requires a fixed contract. Unknown calls retain
        // their existing local argument discovery and cannot widen its reads.
        if (!Direct && !Known)
          continue;
        for (bool Reverse : {false, true}) {
          SCOPED_TRACE(Direct);
          SCOPED_TRACE(Known);
          SCOPED_TRACE(Reverse);
          BinaryImage Image;
          Image.Arch = TheArch;
          Image.Format = BinaryFormat::ELF;
          MedFunc F;
          F.Entry = Text;
          for (int I = 0; I < 5; ++I) {
            auto &B = F.Blocks.emplace_back();
            B.Id = I;
            B.StartAddr = Text + I * 16;
            B.EndAddr = B.StartAddr + 16;
          }
          const auto Edge = [&](int From, int To) {
            F.Blocks[From].Succs.push_back(To);
            F.Blocks[To].Preds.push_back(From);
          };
          Edge(0, 1);
          Edge(0, 2);
          Edge(1, 3);
          Edge(2, 3);
          Edge(3, 4);
          MedVar Wide;
          Wide.Kind = MedVar::Reg;
          Wide.TheArch = TheArch;
          Wide.RegOff = TRI.FPParamRegs[0];
          Wide.Id = 100;
          Wide.SSAVer = 1;
          Wide.Size = 16;
          MedVar Narrow = Wide;
          Narrow.Id = 101;
          Narrow.Size = 8;
          PhiNode Full;
          Full.Output = Wide;
          Full.Args = {{1, MedVar::makeConst(0x40A00000, 16)},
                       {2, MedVar::makeConst(0, 16)}};
          PhiNode OldView;
          OldView.Output = Narrow;
          OldView.Args = {{1, MedVar::makeUnspecified(8, TheArch)},
                          {2, MedVar::makeConst(0, 8)}};
          F.Blocks[3].Phis = Reverse ? std::vector<PhiNode>{Full, OldView}
                                     : std::vector<PhiNode>{OldView, Full};
          MedOp Call;
          Call.Opcode = NdOp::CALL;
          Call.addInput(MedVar::makeConst(Callee, 8));
          F.Blocks[Direct ? 3 : 4].Ops.push_back(Call);
          std::map<va_t, int> Integers{{Callee, 0}}, Total = Integers;
          const std::map<va_t, int> Floating{{Callee, 1}};
          const std::map<va_t, std::vector<uint64_t>> Registers{
              {Callee, {TRI.FPParamRegs[0]}}};
          const std::map<va_t, std::map<uint64_t, uint16_t>> Widths{
              {Callee, {{TRI.FPParamRegs[0], 4}}}};
          recoverCallAbi(F, TheArch, {}, &Image, &Integers, &Total,
                         Known ? &Floating : nullptr, nullptr, &Registers,
                         nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                         nullptr, nullptr, nullptr, nullptr, &Widths);
          ASSERT_EQ(F.CallInfos.size(), 1u);
          ASSERT_EQ(F.CallInfos[0].Args.size(), 1u);
          const auto &Expected = Known || Reverse ? Wide : Narrow;
          EXPECT_EQ(F.CallInfos[0].Args[0], Expected);
          EXPECT_EQ(F.CallInfos[0].Args[0].Size, Expected.Size);
        }
      }
  }
}

TEST(AAPCS64CallContract, ScalarAndWideFloatingWritesMeetBeforeACall) {
  constexpr va_t Callee = Text + 0x80;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 24)) / 4);
  for (bool Incoming : {false, true}) {
    SCOPED_TRACE(Incoming);
    auto Image =
        makeImage({{Text,
                    {PushFrame, SetFrame, 0x34000060u,     // cbz w0, zero
                     Incoming ? 0x1E204001u : 0x1E229000u, // s1 = s0 / s0 = 5
                     0x14000002u,                          // b join
                     0x2F00E400u,                          // movi d0, 0
                     Call, PopFrame, Ret}},
                   {Callee, {0x1E380000u, Ret}}}, // fcvtzs w0, s0
                  {{Text, "choose_float_view"}, {Callee, "float_to_word"}}, {});
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      Image.Format = Format;
      SCOPED_TRACE(static_cast<int>(Format));
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = {Text, Callee};
        Options.LiftMode = Options.SourceProjection = LLVM;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        ASSERT_TRUE(LLVM
                        ? LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                              nullptr, &Image)
                        : HighCEmitter().emit(Result.HighFuncs, Out, COptions));
        Source += Incoming ? R"C(
int main(void) {
  return choose_float_view(0, 7.0f) != 0 ||
         choose_float_view(1, 7.0f) != 7;
}
)C"
                           : R"C(
int main(void) {
  return choose_float_view(0) != 0 || choose_float_view(1) != 5;
}
)C";
        for (const char *Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(Source, {Level});
      }
    }
  }
}

TEST(AAPCS64CallContract, FloatingSetupDominatesAJoinBeforeTheCall) {
  constexpr va_t Callee = Text + 0x80;
  const uint32_t Call = 0x94000000u | ((Callee - (Text + 32)) / 4);
  auto Image =
      makeImage({{Text,
                  {PushFrame, SetFrame, 0x1E229000u, // S0 = 5
                   0x34000060u, 0x52800021u, 0x14000002u, 0x52800041u,
                   0x2A0103E0u, Call, 0x1E380000u, PopFrame, Ret}},
                 {Callee, {0x1E220001u, 0x1E212800u, Ret}}},
                {{Text, "join_then_call"}, {Callee, "add_floating_input"}}, {});
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
    Image.Format = Format;
    SCOPED_TRACE(static_cast<int>(Format));
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      auto Result = run(Image, Context, {Text, Callee}, LLVM);
      ASSERT_TRUE(Result.Success) << Result.Error;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      CEmitterOptions Options;
      Options.TheArch = Image.Arch;
      Options.Format = Image.Format;
      Options.Image = &Image;
      ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Out, Options,
                                             nullptr, &Image)
                       : HighCEmitter().emit(Result.HighFuncs, Out, Options));
      Source += R"c(
int main(void) {
  return join_then_call(0) != 7 || join_then_call(1) != 6;
}
)c";
      for (const char *Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(Source, {Level});
    }
  }
}

TEST(AAPCS64CallContract, FloatingRecordCallsShareOneFixedPrototype) {
  constexpr va_t Missing = Text + 0x40, Callee = Text + 0xC0;
  auto BL = [](va_t At, va_t To) {
    return 0x94000000u | (static_cast<uint32_t>((To - At) / 4) & 0x3FFFFFFu);
  };
  // The second caller reaches its HFA call through two clobbering calls.
  // Failure to recover S0 there must not invent a shorter callee signature.
  auto Image = makeImage(
      {{Text,
        {PushFrame, SetFrame, 0x528000E0u, 0x1E229000u, BL(Text + 16, Callee),
         0x1E212800u, 0x1E260000u, PopFrame, Ret}},
       {Missing,
        {PushFrame, SetFrame, 0x34000080u, BL(Missing + 12, Plt), 0x14000003u,
         0xD503201Fu, BL(Missing + 24, Plt), 0x528000E0u,
         BL(Missing + 32, Callee), 0x1E212800u, 0x1E260000u, PopFrame, Ret}},
       {Callee, {0x1E204001u, 0x1E220000u, Ret}},
       {Plt, pltEntry(Plt, Got)}},
      {{Text, "known_hfa_input"},
       {Missing, "missing_hfa_input"},
       {Callee, "shared_hfa"}},
      {"getuid"});
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
    Image.Format = Format;
    SCOPED_TRACE(static_cast<int>(Format));
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      PipelineAnalysisCache Cache;
      for (const auto &Entries : {std::set<va_t>{Text, Missing},
                                  std::set<va_t>{Text, Missing, Callee},
                                  std::set<va_t>{Text, Missing}}) {
        SCOPED_TRACE(Entries.size());
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = Entries;
        Options.AnalysisCache = &Cache;
        Options.LiftMode = Options.SourceProjection = LLVM;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        ASSERT_TRUE(LLVM
                        ? LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                              nullptr, &Image)
                        : HighCEmitter().emit(Result.HighFuncs, Out, COptions));
        if (Entries.size() == 2) {
          Source += LLVM ? "\ntypedef uint64_t hfa_word;\n"
                         : "\ntypedef int64_t hfa_word;\n";
          Source += R"c(
__typeof__(shared_hfa(0, 0.0f)) shared_hfa(hfa_word integer, float value) {
  __typeof__(shared_hfa(0, 0.0f)) result;
  float fields[2] = {(float)(int32_t)integer, value};
  __builtin_memcpy(&result, fields, sizeof(fields));
  return result;
}
)c";
        }
        Source += R"c(
#include <signal.h>
#include <stdlib.h>
static void expected_trap(int sig) { _Exit(0); }
int main(void) {
  if ((uint32_t)known_hfa_input() != UINT32_C(0x41400000)) return 1;
  signal(SIGILL, expected_trap);
#ifdef SIGTRAP
  signal(SIGTRAP, expected_trap);
#endif
  missing_hfa_input(0);
  return 2;
}
)c";
        llvm::SmallVector<llvm::StringRef, 2> Arguments{"-O0"};
#ifdef NEVERD_TEST_GETUID_INCLUDE
        source_call_execution_test::checkPosixSyntax(Source);
        Arguments.push_back("-I" NEVERD_TEST_GETUID_INCLUDE);
#endif
        for (const char *Level : {"-O0", "-O2"}) {
          Arguments.front() = Level;
          source_call_execution_test::compileAndRun(Source, Arguments);
        }
      }
    }
  }
}

TEST(AAPCS64CallContract, APLTEntryPassesTheArgumentsOfItsImport) {
  // islower takes one argument, which its PLT entry passes on in x0 without
  // writing it; getuid takes none.
  constexpr va_t Lower = Plt, Uid = Plt + 0x10;
  const BinaryImage Img =
      makeImage({{Lower, pltEntry(Lower, Got)}, {Uid, pltEntry(Uid, Got + 8)}},
                {}, {"islower", "getuid"});
  ASSERT_NE(Img.findImportAt(Lower), nullptr);
  const std::string Source = highC(Img, {Lower, Uid});
  const std::string LowerBody = body(Source, "sub_10100");
  ASSERT_FALSE(LowerBody.empty()) << Source;
  EXPECT_NE(LowerBody.find("sub_10100(int64_t arg0)"), std::string::npos)
      << LowerBody;
  EXPECT_NE(LowerBody.find("islower(arg0)"), std::string::npos) << LowerBody;
  EXPECT_EQ(LowerBody.find("unknown value"), std::string::npos) << LowerBody;
  const std::string UidBody = body(Source, "sub_10110");
  ASSERT_FALSE(UidBody.empty()) << Source;
  EXPECT_NE(UidBody.find("sub_10110(void)"), std::string::npos) << UidBody;
  EXPECT_NE(UidBody.find("getuid()"), std::string::npos) << UidBody;
}

TEST(AAPCS64CallContract, PLTEntriesOfVariadicSystemCallsPassTheirArgsOn) {
  // syscall reads at most six arguments after the number, ptrace three after
  // the request and prctl four after the option.  Each entry passes every
  // argument on, which C does one by one.
  constexpr va_t Sys = Plt, Trace = Plt + 0x10, Control = Plt + 0x20;
  const BinaryImage Img = makeImage({{Sys, pltEntry(Sys, Got)},
                                     {Trace, pltEntry(Trace, Got + 8)},
                                     {Control, pltEntry(Control, Got + 16)}},
                                    {}, {"syscall", "ptrace", "prctl"});
  const std::string Source = highC(Img, {Sys, Trace, Control});
  EXPECT_NE(Source.find("long sub_10100(long arg0, ...) {"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("return syscall(arg0, argument1, argument2, "
                        "argument3, argument4, argument5, argument6);"),
            std::string::npos)
      << Source;
  // glibc's request is an enumeration, which <sys/ptrace.h> declares.
  EXPECT_NE(Source.find("#include <sys/ptrace.h>"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("long sub_10110(enum __ptrace_request arg0, ...) {"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("return ptrace(arg0, argument1, argument2, "
                        "argument3);"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("int sub_10120(int arg0, ...) {"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("return prctl(arg0, argument1, argument2, argument3, "
                        "argument4);"),
            std::string::npos)
      << Source;
}

TEST(AAPCS64CallContract, PLTEntriesPassArgumentsOnAsTheirCLibraryDeclares) {
  // Bionic's ptrace and ioctl take their requests as ints, which glibc's
  // headers declare an enumeration and an unsigned long: the entries declare
  // them as <sys/ptrace.h> and <sys/ioctl.h> do.
  constexpr va_t Trace = Plt, Control = Plt + 0x10;
  BinaryImage Img = makeImage(
      {{Trace, pltEntry(Trace, Got)}, {Control, pltEntry(Control, Got + 8)}},
      {}, {"ptrace", "ioctl"});
  Img.ELFMetadata.emplace();
  Img.ELFMetadata->Interpreter = "/system/bin/linker64";
  const std::string Source = highC(Img, {Trace, Control});
  EXPECT_NE(Source.find("extern long ptrace(int, ...);"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("long sub_10100(int arg0, ...) {"), std::string::npos)
      << Source;
  EXPECT_EQ(Source.find("__ptrace_request"), std::string::npos) << Source;
  EXPECT_NE(Source.find("extern int ioctl(int, int, ...);"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("int sub_10110(int arg0, int arg1, ...) {"),
            std::string::npos)
      << Source;
}

TEST(AAPCS64CallContract, APLTEntryInLLVMCCallsItsImportByName) {
  // The entry calls the word it loads from islower's slot.  Its function is
  // not islower, which it calls by that name as <ctype.h> declares it; the
  // word is no value of the C.
  const BinaryImage Img =
      makeImage({{Plt, pltEntry(Plt, Got)}}, {}, {"islower"});
  llvm::LLVMContext Ctx;
  llvm::SMDiagnostic Error;
  const auto Module = llvm::parseAssemblyString(R"(
target triple = "aarch64-unknown-linux-gnu"
@__nd_codeptr_20000 = external global i64
define i64 @sub_10100(i64 %arg0) {
  %ld = load volatile i64, ptr @__nd_codeptr_20000, align 8
  %fn = inttoptr i64 %ld to ptr
  %call = tail call i64 %fn(i64 %arg0)
  ret i64 %call
}
)",
                                                Error, Ctx);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, nullptr, &Img,
                                  Module->getFunction("sub_10100")));
  EXPECT_NE(Source.find("#include <ctype.h>"), std::string::npos) << Source;
  EXPECT_NE(Source.find("uint64_t sub_10100(uint64_t arg0) {"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("return islower(arg0);"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("volatile"), std::string::npos) << Source;
}

TEST(AAPCS64CallContract, OnlyReachingEntryRegistersBecomeForwardedParameters) {
  for (unsigned Mode : {0, 1, 2, 3}) {
    SCOPED_TRACE(Mode);
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Format = BinaryFormat::ELF;
    MedFunc F;
    F.Entry = Text;
    F.CC = CallingConv::ARM_AAPCS;
    F.Blocks.emplace_back();
    F.Blocks.front().Id = 0;
    F.Blocks.front().StartAddr = Text;
    F.Blocks.front().EndAddr = Text + 16;
    auto Call = [](va_t Target) {
      MedOp Op;
      Op.Opcode = NdOp::CALL;
      Op.addInput(MedVar::makeConst(Target, 8));
      return Op;
    };
    if (Mode == 1)
      F.Blocks.front().Ops.push_back(Call(Text + 0x80));
    if (Mode >= 2) {
      F.Blocks.emplace_back();
      F.Blocks.back().Id = 1;
      F.Blocks.back().StartAddr = Text + 32;
      F.Blocks.back().EndAddr = Text + 48;
      if (Mode == 2)
        F.ModuleAnalysisRoots.insert(Text + 32);
      else
        F.Blocks.back().ExceptionalPreds.emplace_back();
    }
    F.Blocks.back().Ops.push_back(Call(Text + 0x40));
    std::map<va_t, int> Regs{{Text + 0x40, 3}}, Total = Regs;
    recoverCallAbi(F, Image.Arch, {}, &Image, &Regs, &Total);
    ASSERT_FALSE(F.CallInfos.empty());
    const auto &C = F.CallInfos.back();
    ASSERT_EQ(C.Args.size(), 3u);
    if (Mode == 0) {
      EXPECT_EQ(F.Params.size(), 3u);
      for (const auto &V : C.Args)
        EXPECT_EQ(V.Kind, MedVar::Param);
    } else {
      EXPECT_TRUE(F.Params.empty());
      for (const auto &V : C.Args)
        EXPECT_EQ(V.Kind, MedVar::Unspecified);
    }
  }
}

TEST(AAPCS64CallContract, CallEffectsFollowDeepLowerAddressChainsToCompletion) {
  constexpr va_t First = 0x10000, Zero = 0x20000, One = 0x20040,
                 Caller = 0x30000;
  constexpr size_t Chain = 273; // Exceeds the former 256-callee cutoff.
  auto BL = [](va_t At, va_t Target) {
    return 0x94000000u | (uint32_t((Target - At) / 4) & 0x03ffffffu);
  };
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  auto Text = codeSegment(".text", First, Caller - First + 0x100);
  auto Add = [&](va_t At, const char *Name, std::vector<uint32_t> Words) {
    place(Text, At, Words);
    auto S = Symbol::makeFunc(At);
    S.Name = Name;
    S.Size = Words.size() * 4;
    Image.Symbols.push_back(std::move(S));
  };
  for (size_t I = 0; I <= Chain; ++I) {
    const auto At = First + I * 32;
    if (I != Chain)
      Add(At, "", {PushFrame, SetFrame, BL(At + 8, At + 32), PopFrame, Ret});
    else
      Add(At, "", {0xD2800120u, Ret}); // mov x0, 9
  }
  Add(Zero, "takes_none", {0xD28000e0u, Ret}); // mov x0, 7
  Add(One, "takes_one", {0xF900001fu, Ret});   // str xzr, [x0]
  Add(Caller, "selected_caller",
      {PushFrame, SetFrame, BL(Caller + 8, First), BL(Caller + 12, Zero),
       BL(Caller + 16, One), PopFrame, Ret});
  Image.Segments.push_back(std::move(Text));
  llvm::LLVMContext Context;
  const auto Result = run(Image, Context, {Caller});
  ASSERT_TRUE(Result.Success) << Result.Error;
  ASSERT_TRUE(Result.OmittedCallees);
  std::set<va_t> Summarized;
  for (const auto &F : Result.OmittedCallees->Bodies)
    Summarized.insert(F->Entry);
  EXPECT_TRUE(Summarized.contains(Zero));
  EXPECT_TRUE(Summarized.contains(One));
  // The source-signature memo is separate; check the complete machine effect
  // closure itself, including the deepest callee's X0 write at every caller.
  for (size_t I = 0; I <= Chain; ++I) {
    const va_t At = First + I * 32;
    ASSERT_TRUE(Result.CallMayWriteGPRs.count(At)) << I;
    EXPECT_TRUE(Result.CallMayWriteGPRs.at(At) & 1u) << I;
    ASSERT_TRUE(Result.CallBodyMayWriteGPRs.count(At)) << I;
    EXPECT_EQ(Result.CallBodyMayWriteGPRs.at(At), 0xFFFF0001u) << I;
  }
  const auto &Function = Result.MedFuncs.front();
  unsigned Checked = 0;
  for (const auto &Call : Function.CallInfos)
    if (Call.TargetAddr == Zero || Call.TargetAddr == One) {
      EXPECT_EQ(Call.Args.size(), Call.TargetAddr == Zero ? 0u : 1u);
      ++Checked;
    }
  EXPECT_EQ(Checked, 2u);
}

TEST(AAPCS64CallContract, EveryDirectCalleeGetsItsArgumentBound) {
  constexpr va_t First = 0x10000, Caller = 0x30000;
  constexpr size_t Count =
      limits::pipeline::kPipelineCallAbiMaxTransitiveCalleeReads + 9;
  auto BL = [](va_t At, va_t Target) {
    return 0x94000000u | (uint32_t((Target - At) / 4) & 0x03ffffffu);
  };
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
    SCOPED_TRACE(static_cast<int>(Format));
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Format = Format;
    auto Text = codeSegment(".text", First, Caller - First + Count * 12 + 32);
    auto Add = [&](va_t At, std::vector<uint32_t> Words) {
      place(Text, At, Words);
      auto Symbol = Symbol::makeFunc(At);
      Symbol.Size = Words.size() * 4;
      Image.Symbols.push_back(std::move(Symbol));
    };
    std::vector<uint32_t> Words{PushFrame, SetFrame};
    for (size_t I = 0; I < Count; ++I) {
      // Every callee reads exactly x0. x1 is deliberately set at each call:
      // a caller-setup fallback must not turn that dead value into an arg.
      Add(First + I * 16, {0xF900001fu, Ret}); // str xzr, [x0]
      Words.push_back(0xD2801000u);            // mov x0, 0x80
      Words.push_back(0xD2800121u);            // mov x1, 9
      Words.push_back(BL(Caller + Words.size() * 4, First + I * 16));
    }
    Words.insert(Words.end(), {PopFrame, Ret});
    Add(Caller, std::move(Words));
    Image.Segments.push_back(std::move(Text));
    llvm::LLVMContext Context;
    const auto Result = run(Image, Context, {Caller});
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_TRUE(Result.OmittedCallees);
    std::set<va_t> Summarized;
    for (const auto &F : Result.OmittedCallees->Bodies)
      Summarized.insert(F->Entry);
    for (size_t I = 0; I < Count; ++I)
      EXPECT_TRUE(Summarized.contains(First + I * 16)) << I;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    const auto &Calls = Result.MedFuncs.front().CallInfos;
    ASSERT_EQ(Calls.size(), Count);
    for (const auto &Call : Calls) {
      SCOPED_TRACE(Call.TargetAddr);
      ASSERT_EQ(Call.Args.size(), 1u);
      EXPECT_TRUE(Call.Args.front().isConst());
      EXPECT_EQ(Call.Args.front().ConstVal, 0x80u);
    }
  }
}

TEST(AAPCS64CallContract, LargeCalleeSignaturesDoNotNeedStructuredHighIR) {
  constexpr va_t Caller = Text, Callee = Text + 0x40;
  for (bool ManyBlocks : {false, true}) {
    SCOPED_TRACE(ManyBlocks);
    const size_t Count = ManyBlocks ? limits::kMaxStructurableMedBlocks + 1
                                    : limits::kMaxSSANodes + 1;
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(Format));
      BinaryImage Image;
      Image.Arch = Arch::AArch64;
      Image.Bits = Bitness::Bits64;
      Image.Format = Format;
      std::vector<uint32_t> Body;
      for (size_t I = 0; I < Count; ++I) {
        Body.push_back(0xF900001Fu); // str xzr, [x0]
        if (ManyBlocks)
          Body.push_back(0x14000001u); // b next instruction
      }
      Body.push_back(Ret);
      auto Code = codeSegment(".text", Caller, 0x40 + Body.size() * 4);
      place(Code, Callee, Body);
      place(Code, Caller,
            {PushFrame, SetFrame, 0xD2801000u, 0xD2800121u,
             0x94000000u | uint32_t((Callee - (Caller + 16)) / 4), PopFrame,
             Ret});
      Image.Segments.push_back(std::move(Code));
      for (va_t At : {Caller, Callee}) {
        auto Symbol = Symbol::makeFunc(At);
        Symbol.Size = At == Caller ? 28 : Body.size() * 4;
        Image.Symbols.push_back(std::move(Symbol));
      }
      PipelineAnalysisCache Cache;
      for (const auto &Entries :
           {std::set<va_t>{Caller}, std::set<va_t>{Caller, Callee},
            std::set<va_t>{Caller}}) {
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = Entries;
        Options.AnalysisCache = &Cache;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        for (const auto &F : Result.MedFuncs)
          if (F.Entry == Caller) {
            ASSERT_EQ(F.CallInfos.size(), 1u);
            EXPECT_EQ(F.CallInfos.front().Args.size(), 1u);
          }
      }
    }
  }
}

TEST(AAPCS64CallContract, OpaqueVariadicVectorKeepsItsWholeRegister) {
  // The format is an incoming pointer, with no immutable format or scalar
  // consumption proof. Both halves of q0 belong to the physical call.
  for (bool Indirect : {false, true}) {
    SCOPED_TRACE(Indirect);
    std::vector<uint32_t> Words{PushFrame, SetFrame,
                                0x3DC00020}; // ldr q0, [x1]
    if (Indirect)
      Words.insert(Words.end(),
                   {adrp(16, Text + 12, Got), ldrX(17, 16, Got), blr(17)});
    else
      Words.push_back(0x94000000u | uint32_t((Plt - (Text + 12)) / 4));
    Words.insert(Words.end(), {PopFrame, Ret});
    const auto Image = makeImage({{Text, Words}, {Plt, pltEntry(Plt, Got)}},
                                 {{Text, "opaque_vector_call"}}, {"printf"});
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text};
      Options.LiftMode = LLVM;
      Options.SourceProjection = LLVM;
      auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      ASSERT_EQ(Result.MedFuncs.front().CallInfos.size(), 1u);
      const auto &Call = Result.MedFuncs.front().CallInfos.front();
      ASSERT_EQ(Call.IntegerRegisterArgCount, 2);
      ASSERT_EQ(Call.FloatingRegisterArgCount, 1);
      ASSERT_EQ(Call.Args.size(), 3u);
      EXPECT_EQ(Call.VarArgFixedCount, 1);
      EXPECT_EQ(Call.Args.back().Size, 16);
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        bool Found = false;
        for (const auto &Function : *Result.LlvmModule)
          for (const auto &Block : Function)
            for (const auto &Instruction : Block)
              if (const auto *C = llvm::dyn_cast<llvm::CallBase>(&Instruction);
                  C && ((Indirect && C->isIndirectCall()) ||
                        (C->getCalledFunction() &&
                         C->getCalledFunction()->getName() == "printf"))) {
                Found = true;
                ASSERT_EQ(C->arg_size(), 3u);
                EXPECT_TRUE(C->getArgOperand(2)->getType()->isVectorTy());
                EXPECT_EQ(
                    C->getArgOperand(2)->getType()->getPrimitiveSizeInBits(),
                    128u);
              }
        EXPECT_TRUE(Found);
        ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                        nullptr, &Image));
      } else {
        ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, COptions));
      }
      EXPECT_NE(Source.find("vector_size(16)"), std::string::npos) << Source;
      EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
      // Run the emitted C's complete payload transport on the host. The LLVM
      // type assertion above separately checks the original target's bank.
      const std::string Oracle = R"oracle(
  #include <stdarg.h>
  typedef uint8_t payload __attribute__((vector_size(16)));
  static int fixture_printf(const char *format, ...) {
    va_list args;
    va_start(args, format);
    const void *expected = (const void *)(uintptr_t)va_arg(args, expected_carrier);
    payload value = va_arg(args, payload);
    va_end(args);
    return strcmp(format, "opaque") == 0 &&
                   memcmp(&value, expected, sizeof(value)) == 0 ? 123 : -1;
  }
  int main(void) {
    payload value = {0x80, 0x13, 0x42, 0xff, 0x7a, 0, 0xb1, 0x26,
                     0x31, 0x73, 0x29, 0xcd, 0xee, 0x54, 0x17, 0x99};
    return opaque_vector_call((uintptr_t)"opaque", &value) == 123 ? 0 : 1;
  }
  )oracle";
      for (const char *Optimization : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            "#include <stdio.h>\n#include <string.h>\n"
            "static int fixture_printf(const char *, ...);\n"
            "#undef printf\n#define printf fixture_printf\n" +
                Source +
                (LLVM ? "typedef uint64_t expected_carrier;\n"
                      : "typedef uintptr_t expected_carrier;\n") +
                Oracle,
            {Optimization});
    }
  }
}

TEST(AAPCS64CallContract, VariadicVectorBankProofDoesNotGuessAScalar) {
  MedCallInfo Call;
  Call.VarArgFixedCount = 1;
  Call.IntegerRegisterArgCount = 2;
  Call.FloatingRegisterArgCount = 1;
  Call.Args = {MedVar::makeConst(0, 8), MedVar::makeConst(0, 8),
               MedVar::makeUnspecified(16, Arch::AArch64),
               MedVar::makeUnspecified(16, Arch::AArch64)};
  for (Arch A : {Arch::AArch64, Arch::X64, Arch::X86, Arch::ARM})
    for (BinaryFormat F : {BinaryFormat::ELF, BinaryFormat::MachO,
                           BinaryFormat::COFF, BinaryFormat::Raw}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(static_cast<int>(F));
      const bool Supported = (A == Arch::AArch64 && F == BinaryFormat::ELF) ||
                             (A == Arch::X64 && (F == BinaryFormat::ELF ||
                                                 F == BinaryFormat::MachO));
      EXPECT_EQ(recoveredVariadicVectorArgument(Call, 2, A, F), Supported);
      for (size_t Other : {0u, 1u, 3u, 4u})
        EXPECT_FALSE(recoveredVariadicVectorArgument(Call, Other, A, F));
    }
  const auto Supported = [](const MedCallInfo &C) {
    return recoveredVariadicVectorArgument(C, 2, Arch::AArch64,
                                           BinaryFormat::ELF);
  };
  auto Altered = Call;
  Altered.VarArgFixedCount = -1;
  EXPECT_FALSE(Supported(Altered));
  Altered = Call;
  Altered.VarArgFixedCount = 3;
  EXPECT_FALSE(Supported(Altered));
  Altered = Call;
  Altered.IntegerRegisterArgCount = -1;
  EXPECT_FALSE(Supported(Altered));
  Altered = Call;
  Altered.FloatingRegisterArgCount = 3;
  EXPECT_FALSE(Supported(Altered));
  Altered = Call;
  Altered.ArgReadBytes = {0, 0, 8};
  EXPECT_FALSE(Supported(Altered));
  for (uint16_t Bytes : {4, 8, 32}) {
    Altered = Call;
    Altered.Args[2].Size = Bytes;
    EXPECT_FALSE(Supported(Altered));
  }
}

TEST(AAPCS64CallContract, BoundedVariadicImportsDoNotConsumeScratchArguments) {
  class Declared final : public NullDebugContext {
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "prctl")
        return std::nullopt;
      FunctionSym Function;
      Function.Name = Name.str();
      Function.ReturnType = NdType::makeInt(4);
      Function.PrototypeFromHeader = true;
      for (unsigned I = 0; I < 8; ++I)
        Function.Params.push_back({"", NdType::makeInt(8)});
      return Function;
    }
  } Debug;
  struct Case {
    const char *Name;
    size_t Count;
    bool Declared = false;
  };
  for (const auto &[Name, Count, HasDeclaration] :
       {Case{"prctl", 5}, Case{"syscall", 7}, Case{"open", 3},
        Case{"printf", 8}, Case{"prctl", 8, true}}) {
    SCOPED_TRACE(Name);
    SCOPED_TRACE(HasDeclaration);
    std::vector<uint32_t> Words{PushFrame, SetFrame};
    for (unsigned I = 0; I < 8; ++I)
      Words.push_back(0xD2800000u | ((I + 3) << 5) | I);
    const auto At = Text + Words.size() * 4;
    Words.push_back(0x94000000u | uint32_t((Plt - At) / 4));
    Words.insert(Words.end(), {PopFrame, Ret});
    const auto Image = makeImage({{Text, Words}, {Plt, pltEntry(Plt, Got)}},
                                 {{Text, "caller"}}, {Name});
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text};
    const auto Result = Pipeline().run(Image, Context, Options,
                                       HasDeclaration ? &Debug : nullptr);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    ASSERT_EQ(Result.MedFuncs.front().CallInfos.size(), 1u);
    const auto &Call = Result.MedFuncs.front().CallInfos.front();
    ASSERT_EQ(Call.Args.size(), Count);
    for (size_t I = 0; I < Count; ++I) {
      EXPECT_TRUE(Call.Args[I].isConst());
      EXPECT_EQ(Call.Args[I].ConstVal, I + 3);
    }
  }
}

TEST(AAPCS64CallContract, LinuxSyscallImportsReadTheNumberedArguments) {
  class Declared final : public NullDebugContext {
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "syscall")
        return std::nullopt;
      FunctionSym Function;
      Function.Name = Name.str();
      Function.ReturnType = NdType::makeInt(8);
      Function.PrototypeFromHeader = true;
      for (unsigned I = 0; I < 8; ++I)
        Function.Params.push_back({"", NdType::makeInt(8)});
      return Function;
    }
  } Debug;
  struct Case {
    uint16_t Number;
    size_t Count;
    bool FreeBSD = false;
    bool WithoutOS = false;
    bool Declared = false;
  };
  for (const auto &C :
       {Case{172, 1}, Case{49, 2}, Case{62, 4}, Case{56, 5}, Case{220, 6},
        Case{222, 7}, Case{65535, 7}, Case{172, 7, true},
        Case{172, 7, false, true}, Case{172, 8, false, false, true}}) {
    SCOPED_TRACE(C.Number);
    SCOPED_TRACE(C.FreeBSD);
    SCOPED_TRACE(C.WithoutOS);
    SCOPED_TRACE(C.Declared);
    std::vector<uint32_t> Code{PushFrame, SetFrame,
                               0xD2800000u | (uint32_t(C.Number) << 5)};
    for (unsigned I = 1; I < 8; ++I)
      Code.push_back(0xD2800000u | ((10 + I) << 5) | I);
    const va_t CallAt = Text + Code.size() * 4;
    Code.push_back(0x94000000u | uint32_t((Plt - CallAt) / 4));
    Code.insert(Code.end(), {PopFrame, Ret});
    auto Image = makeImage({{Text, Code}, {Plt, pltEntry(Plt, Got)}},
                           {{Text, "syscall_caller"}}, {"syscall"});
    if (!C.WithoutOS) {
      Image.ELFMetadata.emplace();
      Image.ELFMetadata->OSABI =
          C.FreeBSD ? llvm::ELF::ELFOSABI_FREEBSD : llvm::ELF::ELFOSABI_NONE;
    }
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text};
      Options.LiftMode = LLVM;
      Options.SourceProjection = LLVM;
      auto Result = Pipeline().run(Image, Context, Options,
                                   C.Declared ? &Debug : nullptr);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      const auto &Calls = Result.MedFuncs.front().CallInfos;
      ASSERT_EQ(Calls.size(), 1u);
      ASSERT_EQ(Calls.front().Args.size(), C.Count);
      for (size_t I = 0; I < C.Count; ++I) {
        EXPECT_TRUE(Calls.front().Args[I].isConst());
        EXPECT_EQ(Calls.front().Args[I].ConstVal, I ? 10 + I : C.Number);
      }
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        const auto *Caller = Result.LlvmModule->getFunction("syscall_caller");
        ASSERT_NE(Caller, nullptr);
        const llvm::CallBase *Call = nullptr;
        for (const auto &Block : *Caller)
          for (const auto &I : Block)
            if (const auto *Each = llvm::dyn_cast<llvm::CallBase>(&I);
                Each && Each->getCalledFunction() &&
                Each->getCalledFunction()->getName() == "syscall")
              Call = Each;
        ASSERT_NE(Call, nullptr);
        EXPECT_EQ(Call->arg_size(), C.Count);
      }
    }
  }
}

TEST(AAPCS64CallContract, LinuxSyscallJoinsKeepEveryPossibleRead) {
  struct Case {
    uint16_t First, Second;
    size_t Count;
  };
  for (const auto &C :
       {Case{172, 56, 5}, Case{56, 222, 7}, Case{172, 65535, 7}}) {
    SCOPED_TRACE(C.First);
    SCOPED_TRACE(C.Second);
    std::vector<uint32_t> Code{PushFrame,
                               SetFrame,
                               0xB4000060, // cbz x0,second
                               0xD2800000u | (uint32_t(C.First) << 5),
                               0x14000002, // b joined
                               0xD2800000u | (uint32_t(C.Second) << 5)};
    for (unsigned I = 1; I < 8; ++I)
      Code.push_back(0xD2800000u | ((10 + I) << 5) | I);
    const va_t CallAt = Text + Code.size() * 4;
    Code.push_back(0x94000000u | uint32_t((Plt - CallAt) / 4));
    Code.insert(Code.end(), {PopFrame, Ret});
    auto Image = makeImage({{Text, Code}, {Plt, pltEntry(Plt, Got)}},
                           {{Text, "joined_syscall"}}, {"syscall"});
    Image.ELFMetadata.emplace();
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text};
      Options.LiftMode = Options.SourceProjection = LLVM;
      auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      const auto &Calls = Result.MedFuncs.front().CallInfos;
      ASSERT_EQ(Calls.size(), 1u);
      EXPECT_EQ(Calls.front().Args.size(), C.Count);
    }
  }
}

TEST(AAPCS64CallContract, LinuxSyscallUnusedClobbersDoNotTrap) {
  // One predecessor preserves x6; the other calls getpid, which may clobber
  // it. openat does not consume x6, but mmap does. A name or maximum-arity
  // bound alone cannot distinguish these observations.
  for (uint16_t Number : {56, 222}) {
    SCOPED_TRACE(Number);
    std::vector<uint32_t> Code{PushFrame,
                               SetFrame,
                               0xD28002E6, // mov x6,23
                               0xB4000040, // cbz x0,join
                               0x94000000u |
                                   uint32_t((Plt + 16 - (Text + 16)) / 4),
                               0xD2800000u | (uint32_t(Number) << 5)};
    for (unsigned I = 1; I < 6; ++I)
      Code.push_back(0xD2800000u | ((10 + I) << 5) | I);
    const va_t CallAt = Text + Code.size() * 4;
    Code.push_back(0x94000000u | uint32_t((Plt - CallAt) / 4));
    Code.insert(Code.end(), {PopFrame, Ret});
    auto Image =
        makeImage({{Text, Code},
                   {Plt, pltEntry(Plt, Got)},
                   {Plt + 16, pltEntry(Plt + 16, Got + 8)}},
                  {{Text, "conditional_syscall"}}, {"syscall", "getpid"});
    Image.ELFMetadata.emplace();
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions PipelineOpts;
      PipelineOpts.EmitDumpOutput = false;
      PipelineOpts.OnlyFunctionEntries = {Text};
      PipelineOpts.LiftMode = LLVM;
      PipelineOpts.SourceProjection = LLVM;
      auto Result = Pipeline().run(Image, Context, PipelineOpts);
      ASSERT_TRUE(Result.Success) << Result.Error;
      CEmitterOptions Options;
      Options.TheArch = Image.Arch;
      Options.Format = Image.Format;
      Options.Image = &Image;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, Options));
      } else {
        ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, Options));
      }
      source_call_execution_test::checkPosixSyntax(Source);
      const std::string Caller = body(Source, "conditional_syscall");
      ASSERT_FALSE(Caller.empty()) << Source;
      EXPECT_EQ(Caller.find("__builtin_trap()") != std::string::npos,
                Number == 222)
          << Caller;
      // Only the emitted scalar C executes on the host, with both imports
      // replaced by an observation fixture. No Linux syscall is executed.
      const std::string Program =
          std::string(R"(
#include <stdint.h>
#include <stdarg.h>
#include <setjmp.h>
static jmp_buf missing;
static void missing_value(void) { longjmp(missing, 1); }
#define __builtin_trap() missing_value()
static int32_t getpid(void) { return 17; }
static int64_t observed_syscall(int64_t number, ...) {
  va_list ap;
  va_start(ap, number);
  int64_t result = 0;
  for (int i = 0; i < (number == 56 ? 4 : 6); ++i)
    result += va_arg(ap, int64_t);
  va_end(ap);
  return result;
}
#define WORD(x) ((void)sizeof(char[sizeof(x) == sizeof(int64_t) ? 1 : -1]), (x))
)") +
          (Number == 56
               ? "#define syscall(n,a,b,c,d) "
                 "observed_syscall(n,WORD(a),WORD(b),WORD(c),WORD(d))\n"
               : "#define syscall(n,a,b,c,d,e,f) "
                 "observed_syscall(n,WORD(a),WORD(b),WORD(c),WORD(d),"
                 "WORD(e),WORD(f))\n") +
          Caller +
          (Number == 56 ? "\nint main(void) { return "
                          "conditional_syscall(0) != 50 || "
                          "conditional_syscall(1) != 50; }\n"
                        : "\nint main(void) { "
                          "if (conditional_syscall(0) != 88) return 1; "
                          "if (!setjmp(missing)) { conditional_syscall(1); "
                          "return 2; } return 0; }\n");
      for (const char *Optimization : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Program, {Optimization, "-fsanitize=undefined",
                      "-fno-sanitize-recover=undefined"});
    }
  }
}

/// lower(c) tail-calls islower and bump(c) returns toupper(c) + 1, each
/// through the GOT slot the call loads, as -fno-plt builds them.
BinaryImage makeGOTCalls() {
  constexpr va_t Lower = Text, Bump = Text + 0x10;
  constexpr va_t LowerSlot = Got, BumpSlot = Got + 8;
  return makeImage(
      {{Lower, {adrp(1, Lower, LowerSlot), ldrX(1, 1, LowerSlot), br(1)}},
       {Bump,
        {PushFrame, SetFrame, adrp(8, Bump + 8, BumpSlot), ldrX(8, 8, BumpSlot),
         blr(8), AddW0One, PopFrame, Ret}}},
      {{Lower, "lower"}, {Bump, "bump"}}, {"islower", "toupper"});
}

TEST(AAPCS64CallContract, ACallThroughAGOTSlotPassesTheIncomingArgument) {
  const BinaryImage Img = makeGOTCalls();
  const std::string Source = highC(Img, {Text, Text + 0x10});
  const std::string Lower = body(Source, "lower");
  ASSERT_FALSE(Lower.empty()) << Source;
  EXPECT_NE(Lower.find("lower(int64_t arg0)"), std::string::npos) << Lower;
  EXPECT_NE(Lower.find("islower(arg0)"), std::string::npos) << Lower;
  const std::string Bump = body(Source, "bump");
  ASSERT_FALSE(Bump.empty()) << Source;
  EXPECT_NE(Bump.find("toupper(arg0)"), std::string::npos) << Bump;
  EXPECT_EQ(Source.find("unknown value"), std::string::npos) << Source;
}

TEST(AAPCS64CallContract, TheLLVMRoutePassesTheArgumentThroughAGOTSlot) {
  // The call through the slot passes the function's own argument, whether
  // the emitter calls the import or the word it loads.
  const BinaryImage Img = makeGOTCalls();
  llvm::LLVMContext Ctx;
  const PipelineResult Result = run(Img, Ctx, {Text, Text + 0x10}, true);
  ASSERT_TRUE(Result.Success) << Result.Error;
  ASSERT_TRUE(Result.LlvmModule);
  for (const char *Name : {"lower", "bump"}) {
    SCOPED_TRACE(Name);
    const llvm::Function *Fn = Result.LlvmModule->getFunction(Name);
    ASSERT_NE(Fn, nullptr);
    std::string IR;
    llvm::raw_string_ostream OS(IR);
    Fn->print(OS);
    ASSERT_EQ(Fn->arg_size(), 1u) << IR;
    const llvm::CallInst *Call = nullptr;
    for (const llvm::BasicBlock &Block : *Fn)
      for (const llvm::Instruction &I : Block)
        if (const auto *C = llvm::dyn_cast<llvm::CallInst>(&I);
            C && !llvm::isa<llvm::IntrinsicInst>(C))
          Call = C;
    ASSERT_NE(Call, nullptr) << IR;
    ASSERT_EQ(Call->arg_size(), 1u) << IR;
    EXPECT_EQ(Call->getArgOperand(0)->stripPointerCasts(), Fn->getArg(0)) << IR;
  }
}

/// A shared object that defines g(x) { return x + x; } and calls it through
/// its PLT entry, as `f: b g@plt` does for a preemptible g.  The loader
/// relocates g's slot to g itself.
constexpr va_t OwnG = Text, OwnF = Text + 0x10, OwnStub = Plt;
BinaryImage makeOwnRoutinePLT(const char *Import = "g",
                              const char *Alias = nullptr) {
  constexpr uint32_t AddW0W0 = 0x0B000000u; // add w0, w0, w0
  const uint32_t BranchToStub =
      0x14000000u | (static_cast<uint32_t>(OwnStub - OwnF) >> 2 & 0x3FFFFFF);
  std::vector<std::pair<va_t, const char *>> Functions = {{OwnG, "g"},
                                                          {OwnF, "f"}};
  if (Alias)
    Functions.push_back({OwnG, Alias});
  BinaryImage Img = makeImage({{OwnG, {AddW0W0, Ret}},
                               {OwnF, {BranchToStub}},
                               {OwnStub, pltEntry(OwnStub, Got)}},
                              Functions, {Import},
                              /*Defined=*/true);
  for (unsigned B = 0; B < 8; ++B)
    Img.Segments.back().Data[B] = static_cast<uint8_t>(OwnG >> (8 * B));
  Img.CodePtrRelocSlots.insert(Got);
  return Img;
}

TEST(AAPCS64CallContract,
     ASlotTheLoaderStartsAtThisImagesRoutinePassesItsArgs) {
  // The PLT entry passes g's one argument on, to g by its name.
  const BinaryImage Img = makeOwnRoutinePLT();
  const std::string Source = highC(Img, {OwnG, OwnStub});
  const std::string Entry = body(Source, "sub_10100");
  ASSERT_FALSE(Entry.empty()) << Source;
  EXPECT_NE(Entry.find("sub_10100(int64_t arg0)"), std::string::npos) << Entry;
  EXPECT_TRUE(llvm::Regex("[^[:alnum:]_]g\\(arg0\\)").match(Entry)) << Entry;
  EXPECT_EQ(Entry.find("unknown value"), std::string::npos) << Entry;
}

TEST(AAPCS64CallContract, ACallThroughAnAliasesSlotKeepsTheAliasesName) {
  // libgcc's __lttf2 and __letf2 name one routine: a call through the slot
  // the loader binds to one of them names the routine by that name.
  const BinaryImage Img = makeOwnRoutinePLT("galias", "galias");
  const std::string Source = highC(Img, {OwnG, OwnF, OwnStub});
  for (const char *Name : {"f", "sub_10100"}) {
    SCOPED_TRACE(Name);
    const std::string Body = body(Source, Name);
    ASSERT_FALSE(Body.empty()) << Source;
    EXPECT_TRUE(llvm::Regex("[^[:alnum:]_]galias\\(arg0\\)").match(Body))
        << Body;
  }
}

TEST(AAPCS64CallContract, ACallToThePLTEntryOfItsOwnRoutinePassesItsArgs) {
  // f reaches g through g's PLT entry and passes its argument on, whether
  // or not the entry and g are decompiled with it.
  const BinaryImage Img = makeOwnRoutinePLT();
  for (const std::set<va_t> &Entries :
       {std::set<va_t>{OwnG, OwnF, OwnStub}, std::set<va_t>{OwnF}}) {
    SCOPED_TRACE(Entries.size());
    const std::string Source = highC(Img, Entries);
    const std::string F = body(Source, "f");
    ASSERT_FALSE(F.empty()) << Source;
    EXPECT_NE(F.find("f(int64_t arg0)"), std::string::npos) << F;
    EXPECT_TRUE(llvm::Regex("[^[:alnum:]_]g\\(arg0\\)").match(F)) << F;
    EXPECT_FALSE(llvm::Regex("[^[:alnum:]_]g_[[:xdigit:]]+\\(").match(Source))
        << Source;
  }
  // The LLVM route passes it too, rather than a value of its own: inlined
  // or not, what f returns depends on its argument.
  llvm::LLVMContext Ctx;
  const PipelineResult Result = run(Img, Ctx, {OwnG, OwnF}, true);
  ASSERT_TRUE(Result.Success) << Result.Error;
  ASSERT_TRUE(Result.LlvmModule);
  const llvm::Function *Fn = Result.LlvmModule->getFunction("f");
  ASSERT_NE(Fn, nullptr);
  std::string IR;
  llvm::raw_string_ostream OS(IR);
  Fn->print(OS);
  ASSERT_EQ(Fn->arg_size(), 1u) << IR;
  EXPECT_FALSE(Fn->getArg(0)->use_empty()) << IR;
  for (const llvm::BasicBlock &Block : *Fn)
    for (const llvm::Instruction &I : Block)
      if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(&I);
          Call && !llvm::isa<llvm::IntrinsicInst>(Call))
        for (const llvm::Value *Argument : Call->args())
          EXPECT_FALSE(llvm::isa<llvm::Constant>(Argument)) << IR;
}

TEST(AAPCS64CallContract, WindowsVariadicPrefixSurvivesOmittedCalleeCache) {
  windows_variadic_test::Header Debug;
  Debug.Slot = Got;
  constexpr va_t Caller = Text + 0x80;
  for (unsigned Tail : {0u, 1u, 7u, 8u}) {
    std::vector<uint32_t> Code = {PushFrame, SetFrame,
                                  0xD10043FFu,                // sub sp, sp, #16
                                  0x52800001u | (Tail << 5)}; // mov w1, #Tail
    for (unsigned I = 0; I < Tail; ++I) {
      const unsigned Register = I < 6 ? I + 2 : 8;
      Code.push_back(0x52800000u | (11 * (I + 1) << 5) | Register);
      if (I >= 6)
        Code.push_back(0xF90003E8u | ((I - 6) << 10)); // str x8, [sp, #slot]
    }
    Code.push_back(adrp(16, Text + Code.size() * 4, Got));
    Code.insert(Code.end(), {ldrX(17, 16, Got), blr(17),
                             0x910043FFu, // add sp, sp, #16
                             PopFrame, Ret});
    BinaryImage Image = makeImage(
        {{Text, Code},
         {Caller,
          {PushFrame, SetFrame,
           0x94000000u |
               (static_cast<uint32_t>((Text - (Caller + 8)) / 4) & 0x3FFFFFF),
           PopFrame, Ret}}},
        {{Text, "forward_variadic"}, {Caller, "middle_variadic"}},
        {"fixture_variadic"});
    Image.Format = BinaryFormat::COFF;
    Image.Imports.front().Module = "fixture.dll";
    PipelineAnalysisCache Cache;
    for (const auto &Entries :
         {std::set<va_t>{Text}, std::set<va_t>{Caller},
          std::set<va_t>{Text, Caller}, std::set<va_t>{Caller}})
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(Tail);
        SCOPED_TRACE(LLVM);
        SCOPED_TRACE(Entries.size());
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.LiftMode = LLVM;
        Options.SourceProjection = LLVM;
        Options.OnlyFunctionEntries = Entries;
        Options.AnalysisCache = &Cache;
        auto Result = Pipeline().run(Image, Context, Options, &Debug);
        ASSERT_TRUE(Result.Success) << Result.Error;
        for (const auto &Function : Result.MedFuncs)
          EXPECT_EQ(Function.Params.size(), 1u) << Function.Name;
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        if (LLVM) {
          ASSERT_TRUE(Result.LlvmModule);
          ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                          &Debug, &Image));
        } else {
          ASSERT_TRUE(
              HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
        }
        if (Entries.count(Text))
          source_call_execution_test::compileAndRun(
              Source + windows_variadic_test::oracle(Tail, "forward_variadic"));
        else
          source_call_execution_test::checkSyntax(Source);
      }
  }
}

TEST(AAPCS64CallContract, MixedHeaderScalarsKeepIndependentRegisterBanks) {
  windows_mixed_scalar_test::Header Debug(Got);
  // Only the integer setup changes: d0 and d1 are untouched incoming values.
  // x0/x1/x2/x3 are four source arguments, with the two FP arguments between.
  auto Image =
      makeImage({{Text,
                  {0x528000E0u, 0x52800121u, 0x52800162u, 0xD2824683u,
                   adrp(16, Text + 16, Got), ldrX(17, 16, Got), br(17)}}},
                {{Text, kMixedWrapperName}}, {"fixture_mixed"});
  Image.Format = BinaryFormat::COFF;
  Image.Imports.front().Module = "fixture.dll";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text};
    Options.LiftMode = LLVM;
    Options.SourceProjection = LLVM;
    auto Result = Pipeline().run(Image, Context, Options, &Debug);
    ASSERT_TRUE(Result.Success) << Result.Error;
    if (LLVM) {
      ASSERT_TRUE(Result.LlvmModule);
      const auto *Wrapper = Result.LlvmModule->getFunction(kMixedWrapperName);
      ASSERT_NE(Wrapper, nullptr);
      EXPECT_TRUE(Wrapper->getReturnType()->isDoubleTy());
      ASSERT_EQ(Wrapper->arg_size(), kMixedHeaderFPParameters);
      for (const auto &Parameter : Wrapper->args())
        EXPECT_TRUE(Parameter.getType()->isDoubleTy());
    }
    CEmitterOptions COptions;
    COptions.TheArch = Image.Arch;
    COptions.Format = Image.Format;
    COptions.Image = &Image;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(
        LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions, &Debug,
                                   &Image)
             : HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
    source_call_execution_test::compileAndRun(
        Source + windows_mixed_scalar_test::Provider + kMixedHeaderOracle);
  }
}

TEST(AAPCS64CallContract, VoidFloatingCallsPreserveOutputPointerEffects) {
  class Header : public NullDebugContext {
  public:
    uint16_t Bytes = 4;
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "fixture_void_fp")
        return std::nullopt;
      FunctionSym Function;
      Function.Name = Name.str();
      Function.ReturnType = NdType::makeVoid();
      const auto Float = NdType::makeFloat(Bytes);
      const auto Pointer = NdType::makePtr(Float);
      Function.Params = {
          {"value", Float}, {"first", Pointer}, {"second", Pointer}};
      Function.PrototypeFromHeader = true;
      return Function;
    }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      auto Function = Address == Got || Address == Plt
                          ? resolvePrototype("fixture_void_fp")
                          : std::nullopt;
      if (Function)
        Function->Addr = Address;
      return Function;
    }
  } Debug;
  for (bool Double : {false, true}) {
    Debug.Bytes = Double ? 8 : 4;
    // The callee writes two independent stack slots. Scratch x2 and s1/d1
    // are not arguments, and no return register carries the void call.
    const auto Image = makeImage(
        {{Text,
          {PushFrame, SetFrame, 0xD10083FFu,   // sub sp, sp, #32
           0x910003E0u, 0x910043E1u,           // x0 = sp; x1 = sp + 16
           Double ? 0x1E6F1000u : 0x1E2F1000u, // fmov d0/s0, #1.5
           0xD2800C62u,                        // mov x2, #99
           Double ? 0x1E601001u : 0x1E201001u, // fmov d1/s1, #2
           0x94000000u | uint32_t((Plt - (Text + 32)) / 4),
           Double ? 0xF94003E0u : 0xB94003E0u, // ldr x0/w0, [sp]
           Double ? 0xF9400BE1u : 0xB94013E1u, // ldr x1/w1, [sp, #16]
           Double ? 0xCA010000u : 0x4A010000u, // eor x0/w0, x0/w0, x1/w1
           0x910083FFu, PopFrame, Ret}},
         {Plt, pltEntry(Plt, Got)}},
        {{Text, "output_bits"}}, {"fixture_void_fp"});
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(Double);
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text};
      Options.LiftMode = LLVM;
      Options.SourceProjection = LLVM;
      auto Result = Pipeline().run(Image, Context, Options, &Debug);
      ASSERT_TRUE(Result.Success) << Result.Error;
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        const auto *Callee = Result.LlvmModule->getFunction("fixture_void_fp");
        ASSERT_NE(Callee, nullptr);
        EXPECT_TRUE(Callee->getReturnType()->isVoidTy());
        ASSERT_EQ(Callee->arg_size(), 3u);
        EXPECT_TRUE(Double ? Callee->getArg(0)->getType()->isDoubleTy()
                           : Callee->getArg(0)->getType()->isFloatTy());
      }
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(
          LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions, &Debug,
                                     &Image)
               : HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
      Source += Double ? "\ntypedef double real;\n" : "\ntypedef float real;\n";
      // LLVM's opaque pointers spell void* in C; the physical pointer ABI
      // is identical and the provider still checks both independent writes.
      Source += LLVM ? "void fixture_void_fp(real value, void *first, void "
                       "*second) {\n"
                     : "void fixture_void_fp(real value, real *first, real "
                       "*second) {\n";
      Source += R"(
  *(real *)first = value + 1;
  *(real *)second = value - 1;
}
int main(void) {
)";
      Source +=
          Double
              ? "return (uint64_t)output_bits() != "
                "UINT64_C(0x7fe4000000000000);\n}\n"
              : "return (uint32_t)output_bits() != UINT32_C(0x7f200000);\n}\n";
      for (const char *Optimization : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(Source, {Optimization});
    }
  }
}

TEST(AAPCS64CallContract, WindowsHeaderFloatsSurviveSelectionAndBothEmitters) {
  class Header : public NullDebugContext {
  public:
    uint16_t ReturnBytes = 8, FirstBytes = 8, SecondBytes = 8;
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "fixture_fp")
        return std::nullopt;
      FunctionSym Function;
      Function.Name = Name.str();
      Function.ReturnType = NdType::makeFloat(ReturnBytes);
      Function.Params = {{"x", NdType::makeFloat(FirstBytes)},
                         {"y", NdType::makeFloat(SecondBytes)}};
      Function.PrototypeFromHeader = true;
      return Function;
    }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      auto Function =
          Address == Got ? resolvePrototype("fixture_fp") : std::nullopt;
      if (Function)
        Function->Addr = Address;
      return Function;
    }
  } Debug;
  constexpr va_t Caller = Text + 0x40;
  constexpr va_t Outer = Text + 0x80;
  auto Forward = [](va_t At, va_t Target) {
    const uint32_t Call =
        0x94000000u |
        (static_cast<uint32_t>((Target - (At + 8)) / 4) & 0x3FFFFFF);
    return std::vector<uint32_t>{PushFrame, SetFrame, Call, PopFrame, Ret};
  };
  BinaryImage Image = makeImage(
      {{Text,
        {PushFrame, SetFrame, adrp(16, Text + 8, Got), ldrX(17, 16, Got),
         blr(17), PopFrame, Ret}},
       {Caller, Forward(Caller, Text)},
       {Outer, Forward(Outer, Caller)}},
      {{Text, "forward_fp"}, {Caller, "middle_fp"}, {Outer, "outer_fp"}},
      {"fixture_fp"});
  Image.Format = BinaryFormat::COFF;
  Image.Imports.front().Module = "fixture.dll";
  for (const auto &Widths :
       {std::vector<uint16_t>{4, 4, 4}, std::vector<uint16_t>{8, 8, 8},
        std::vector<uint16_t>{4, 8, 4}, std::vector<uint16_t>{8, 4, 8}}) {
    const uint16_t Bytes = Widths[0];
    Debug.ReturnBytes = Bytes;
    Debug.FirstBytes = Widths[1];
    Debug.SecondBytes = Widths[2];
    PipelineAnalysisCache Cache;
    for (const auto &Entries :
         {std::set<va_t>{Text}, std::set<va_t>{Caller}, std::set<va_t>{Outer},
          std::set<va_t>{Text, Caller}, std::set<va_t>{Text, Caller, Outer},
          std::set<va_t>{Caller, Outer}, std::set<va_t>{Outer}}) {
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(testing::Message()
                     << Bytes << ':' << Widths[1] << ':' << Widths[2]);
        SCOPED_TRACE(Entries.size());
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.LiftMode = LLVM;
        Options.SourceProjection = LLVM;
        Options.OnlyFunctionEntries = Entries;
        Options.AnalysisCache = &Cache;
        auto Result = Pipeline().run(Image, Context, Options, &Debug);
        ASSERT_TRUE(Result.Success) << Result.Error;
        for (const auto &Function : Result.MedFuncs) {
          EXPECT_EQ(Function.Params.size(), 2u) << Function.Name;
          ASSERT_TRUE(Function.ReturnType);
          EXPECT_EQ(Function.ReturnType->Kind, NdTypeKind::Float)
              << Function.Name;
          EXPECT_EQ(Function.ReturnType->Size, Bytes) << Function.Name;
          ASSERT_EQ(Function.TypedParams.size(), 2u);
          for (size_t I = 0; I < Function.TypedParams.size(); ++I) {
            const auto &Parameter = Function.TypedParams[I];
            ASSERT_TRUE(Parameter.Type);
            EXPECT_EQ(Parameter.Type->Kind, NdTypeKind::Float);
            EXPECT_EQ(Parameter.Type->Size, Widths[I + 1]);
          }
        }
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        if (LLVM) {
          ASSERT_TRUE(Result.LlvmModule);
          {
            const char *External = Entries.count(Text)     ? "fixture_fp"
                                   : Entries.count(Caller) ? "forward_fp"
                                                           : "middle_fp";
            const auto *Callee = Result.LlvmModule->getFunction(External);
            if (!Entries.count(Text)) {
              const va_t Omitted = Entries.count(Caller) ? Text : Caller;
              for (const auto &Declaration : *Result.LlvmModule) {
                auto Address = rewrite_source::getOriginalVA(Declaration);
                ASSERT_TRUE(static_cast<bool>(Address));
                if (*Address && **Address == Omitted) {
                  EXPECT_TRUE(Declaration.isDeclaration());
                  Callee = &Declaration;
                }
              }
            }
            std::string IR;
            llvm::raw_string_ostream IROut(IR);
            Result.LlvmModule->print(IROut, nullptr);
            ASSERT_NE(Callee, nullptr) << IR;
            ASSERT_EQ(Callee->arg_size(), 2u) << IR;
            auto Float = [&](uint16_t Size) {
              return Size == 4 ? llvm::Type::getFloatTy(Context)
                               : llvm::Type::getDoubleTy(Context);
            };
            for (const auto &Selected : Result.MedFuncs) {
              const auto *Declaration =
                  Result.LlvmModule->getFunction(Selected.Name);
              ASSERT_NE(Declaration, nullptr) << Selected.Name;
              EXPECT_EQ(Declaration->getReturnType(), Float(Bytes)) << IR;
              ASSERT_EQ(Declaration->arg_size(), Widths.size() - 1);
              for (size_t I = 0; I < Declaration->arg_size(); ++I)
                EXPECT_EQ(Declaration->getArg(I)->getType(),
                          Float(Widths[I + 1]))
                    << IR;
            }
            EXPECT_EQ(Callee->getReturnType(), Float(Bytes)) << IR;
            EXPECT_EQ(Callee->getFunctionType()->getParamType(0),
                      Float(Widths[1]))
                << IR;
            EXPECT_EQ(Callee->getFunctionType()->getParamType(1),
                      Float(Widths[2]))
                << IR;
            if (Entries.count(Text)) {
              const auto *Forward =
                  Result.LlvmModule->getFunction("forward_fp");
              ASSERT_NE(Forward, nullptr);
              bool Indirect = false;
              for (const auto &Block : *Forward)
                for (const auto &Instruction : Block)
                  if (const auto *Call =
                          llvm::dyn_cast<llvm::CallBase>(&Instruction);
                      Call && Call->isIndirectCall()) {
                    Indirect = true;
                    EXPECT_EQ(Call->getFunctionType(),
                              Callee->getFunctionType());
                  }
              EXPECT_TRUE(Indirect) << IR;
            }
          }
          ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                          &Debug, &Image));
        } else {
          ASSERT_TRUE(
              HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
        }
        EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
        const std::string Entry = Entries.count(Outer)    ? "outer_fp"
                                  : Entries.count(Caller) ? "middle_fp"
                                                          : "forward_fp";
        const std::string Provider = Entries.count(Text)     ? "fixture_fp"
                                     : Entries.count(Caller) ? "forward_fp"
                                                             : "middle_fp";
        const std::string Type = Bytes == 4 ? kFloatSpelling : kDoubleSpelling;
        const std::string First =
            Widths[1] == 4 ? kFloatSpelling : kDoubleSpelling;
        const std::string Second =
            Widths[2] == 4 ? kFloatSpelling : kDoubleSpelling;
        source_call_execution_test::compileAndRun(
            Source + llvm::formatv(kHeaderFloatOracle, Type, Provider, First,
                                   Second, Entry)
                         .str());
      }
    }
  }
}

TEST(AAPCS64CallContract, FixedStackOperandsKeepNarrowWidthsAcrossBlocks) {
  class Header : public NullDebugContext {
  public:
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "fixture_stack")
        return std::nullopt;
      FunctionSym Function;
      Function.Name = Name.str();
      Function.PrototypeFromHeader = true;
      Function.PrototypeLibrary = "test-header";
      Function.ReturnType = NdType::makeInt(8, true);
      for (unsigned I = 0; I < 8; ++I)
        Function.Params.emplace_back("a" + std::to_string(I),
                                     NdType::makeInt(8, false));
      Function.Params.emplace_back("value",
                                   NdType::makePtr(NdType::makeInt(8, true)));
      Function.Params.emplace_back("byte", NdType::makeInt(1, false));
      Function.Params.emplace_back("half", NdType::makeInt(2, false));
      return Function;
    }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      auto Function =
          Address == Got ? resolvePrototype("fixture_stack") : std::nullopt;
      if (Function)
        Function->Addr = Address;
      return Function;
    }
  } Debug;
  for (BinaryFormat Format : {BinaryFormat::COFF, BinaryFormat::ELF})
    for (unsigned Split : {0, 1, 2}) {
      SCOPED_TRACE(static_cast<unsigned>(Format));
      SCOPED_TRACE(Split);
      std::vector<uint32_t> Code{0xD10103FF,  // sub sp,sp,64
                                 0xA9037BFD,  // stp x29,x30,[sp,48]
                                 0x910003FD,  // mov x29,sp
                                 0x910083EA,  // add x10,sp,32
                                 0xD280054B,  // mov x11,42
                                 0xF900014B,  // str x11,[x10]
                                 0xF90003EA,  // str x10,[sp]
                                 0x5280156B,  // mov w11,171
                                 0x390023EB,  // strb w11,[sp,8]
                                 0x5282468B,  // mov w11,4660
                                 0x790023EB}; // strh w11,[sp,16]
      if (Split == 1)
        Code.push_back(0x14000001); // b next block
      if (Split == 2)
        Code.insert(Code.end(), {0x10000071, br(17), 0xFFFFFFFF});
      for (unsigned I = 0; I < 8; ++I)
        Code.push_back(0xD2800000 | ((I + 1) << 5) | I);
      const va_t Call = Text + Code.size() * 4;
      Code.insert(Code.end(), {adrp(16, Call, Got), ldrX(17, 16, Got), blr(17),
                               0xA9437BFD, 0x910103FF, Ret});
      auto Image = makeImage({{Text, Code}}, {{Text, "stack_wrapper"}},
                             {"fixture_stack"});
      Image.Format = Format;
      // PIE headers can map low values too. The stored scalar 42 must not
      // become a pointer merely because those bytes have image ownership.
      Segment HeaderBytes;
      HeaderBytes.Name = ".headers";
      HeaderBytes.VA = 0;
      HeaderBytes.Size = HeaderBytes.FileSz = 64;
      HeaderBytes.Data.resize(64);
      HeaderBytes.Flags = SegmentFlags::Readable;
      Image.Segments.push_back(std::move(HeaderBytes));
      Image.Imports.front().Module = "fixture.dll";
      for (bool LLVM : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(LLVM);
          SCOPED_TRACE(NoOpt);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          Options.LiftMode = LLVM;
          Options.SourceProjection = true;
          Options.NoOpt = NoOpt;
          auto Result = Pipeline().run(Image, Context, Options, &Debug);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output,
                                                 COptions, &Debug, &Image)
                           : HighCEmitter().emit(Result.HighFuncs, Output,
                                                 COptions, &Debug));
          const std::string Provider = R"(
int64_t fixture_stack(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                      uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                      int64_t *value, uint8_t byte, uint16_t half) {
  if (a0 != 1 || a1 != 2 || a2 != 3 || a3 != 4 || a4 != 5 || a5 != 6 ||
      a6 != 7 || a7 != 8 || !value || *value != 42 || byte != 171 ||
      half != 4660) __builtin_trap();
  *value = 71;
  return -27;
}
int main(void) { return stack_wrapper() != -27; }
)";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Source + Provider,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
    }
}

TEST(AAPCS64CallContract, AVectorStackCopyForwardsBothScalarArguments) {
  class Header : public NullDebugContext {
  public:
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "fixture_wide_stack")
        return std::nullopt;
      FunctionSym Function;
      Function.Name = Name.str();
      Function.PrototypeFromHeader = true;
      Function.PrototypeLibrary = "test-header";
      Function.ReturnType = NdType::makeInt(8, true);
      for (unsigned I = 0; I < 14; ++I)
        Function.Params.emplace_back(
            "a" + std::to_string(I),
            NdType::makeInt(I == 8 || I == 9 ? 4 : 8, false));
      return Function;
    }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      auto Function = Address == Got ? resolvePrototype("fixture_wide_stack")
                                     : std::nullopt;
      if (Function)
        Function->Addr = Address;
      return Function;
    }
  } Debug;
  // An ordinary compiler-generated fourteen-argument forwarder. Q0 copies
  // arguments 10 and 11 together; it is not an independent vector parameter.
  std::vector<uint32_t> Code{0xD10103FF, // sub sp,sp,64
                             0xA9462FEA, // ldp x10,x11,[sp,96]
                             0xB94043E8, // ldr w8,[sp,64]
                             0xB9404BE9, // ldr w9,[sp,72]
                             0x3DC017E0, // ldr q0,[sp,80]
                             0xB90003E8, // str w8,[sp]
                             0xA902FBEB, // stp x11,x30,[sp,40]
                             0xF90013EA, // str x10,[sp,32]
                             0x3D8007E0, // str q0,[sp,16]
                             0xB9000BE9, // str w9,[sp,8]
                             uint32_t(0x94000000 | ((Plt - (Text + 40)) / 4)),
                             0xF9401BFE, // ldr x30,[sp,48]
                             0x910103FF, // add sp,sp,64
                             Ret};
  for (BinaryFormat Format : {BinaryFormat::COFF, BinaryFormat::ELF})
    for (bool LLVM : {false, true})
      for (bool NoOpt : {false, true}) {
        SCOPED_TRACE(testing::Message()
                     << int(Format) << ':' << LLVM << ':' << NoOpt);
        auto Image =
            makeImage({{Text, Code}, {Plt, pltEntry(Plt, Got)}},
                      {{Text, "wide_stack_forwarder"}}, {"fixture_wide_stack"});
        Image.Format = Format;
        Image.Imports.front().Module = "fixture.dll";
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = {Text};
        Options.LiftMode = LLVM;
        Options.SourceProjection = true;
        Options.NoOpt = NoOpt;
        auto Result = Pipeline().run(Image, Context, Options, &Debug);
        ASSERT_TRUE(Result.Success) << Result.Error;
        std::string Source;
        llvm::raw_string_ostream Output(Source);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output,
                                               COptions, &Debug, &Image)
                         : HighCEmitter().emit(Result.HighFuncs, Output,
                                               COptions, &Debug));
        // A host with word-sized stack slots can pass the execution test
        // even when a missing prototype silently widens both 32-bit slots.
        const auto Declaration = llvm::StringRef(Source)
                                     .split("fixture_wide_stack(")
                                     .second.split(')')
                                     .first;
        EXPECT_EQ(Declaration.count("uint32_t"), 2u) << Source;
        const std::string Provider = R"C(
static unsigned calls;
int64_t fixture_wide_stack(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                          uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                          uint32_t a8, uint32_t a9, uint64_t a10, uint64_t a11,
                          uint64_t a12, uint64_t a13) {
  if (a0 != 1 || a1 != 2 || a2 != 3 || a3 != 4 || a4 != 5 || a5 != 6 ||
      a6 != 7 || a7 != 8 || a8 != 0x1234abcd || a9 != 0x9abc8765 ||
      a10 != UINT64_C(0x1020304050607080) ||
      a11 != UINT64_C(0x8877665544332211) || a12 != 13 || a13 != 14)
    __builtin_trap();
  ++calls;
  return 19;
}
int main(void) {
  return wide_stack_forwarder(1, 2, 3, 4, 5, 6, 7, 8, 0x1234abcd, 0x9abc8765,
                              UINT64_C(0x1020304050607080),
                              UINT64_C(0x8877665544332211), 13, 14) != 19 ||
         calls != 1;
}
)C";
        for (llvm::StringRef Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              Source + Provider,
              {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
      }
}

TEST(AAPCS64CallContract, AFrameSizeBuiltInARegisterBeyondTheLimitIsRefused) {
  // A frame beyond an immediate's reach is subtracted through a register,
  // as Go's runtime.call16777216 does: mov x27, #0x10; movk x27, #N, lsl
  // #16; sub x20, sp, x27; mov sp, x20.  One of 32 MiB is a frame the
  // stack pointer may move to, and converts; one of 2 GiB moves the stack
  // pointer further than it may, and the function is refused by name.
  for (const auto &[High, Converts] :
       {std::pair{0xF2A0401Bu, true},   // movk x27, #0x200, lsl #16
        std::pair{0xF2B0001Bu, false}}) // movk x27, #0x8000, lsl #16
  {
    SCOPED_TRACE(Converts);
    const BinaryImage Image = makeImage({{Text,
                                          {0xD280021Bu, // mov x27, #0x10
                                           High,
                                           0xCB3B63F4u, // sub x20, sp, x27
                                           0x9100029Fu, // mov sp, x20
                                           0xF94003E0u, // ldr x0, [sp]
                                           0x8B3B63F4u, // add x20, sp, x27
                                           0x9100029Fu, // mov sp, x20
                                           Ret}}},
                                        {{Text, "big"}}, {});
    llvm::LLVMContext Context;
    const auto Result = run(Image, Context, {Text});
    EXPECT_EQ(Result.Success, Converts) << Result.Error;
    if (!Converts)
      EXPECT_NE(Result.Error.find("Stack frame larger than"), std::string::npos)
          << Result.Error;
  }
}

TEST(AAPCS64CallContract, AFrameSizeBuiltInARegisterOpensTheFrameBelow) {
  // big_frame(x) opens a frame beyond an immediate's reach through a
  // register, as Go's arm64 code does for one of 4 KiB or more: mov x27,
  // #0x1010; sub x20, sp, x27; stp x29, x30, [x20, #-8]; mov sp, x20. It
  // keeps x in its frame's highest word, which only a register reaches (add
  // x27, sp, #1, lsl #12), hands fixture_fill the address of its lowest,
  // and returns the sum of the two words. fixture_fill writes both through
  // that address, 4 KiB apart: the frame must be the 0x1010 bytes below the
  // entry stack pointer for its writes to be what the function reads. C that
  // took the moved stack pointer for the entry one read other words.
  std::vector<uint32_t> Code{0xD282021Bu, // mov x27, #0x1010
                             0xCB3B63F4u, // sub x20, sp, x27
                             0xA93FFA9Du, // stp x29, x30, [x20, #-8]
                             0x9100029Fu, // mov sp, x20
                             0xD10023FDu, // sub x29, sp, #8
                             0x914007FBu, // add x27, sp, #1, lsl #12
                             0xF9000760u, // str x0, [x27, #8]
                             0x910023E0u, // add x0, sp, #8
                             0x94000000u, // bl fixture_fill
                             0xF94007E1u, // ldr x1, [sp, #8]
                             0x914007FBu, // add x27, sp, #1, lsl #12
                             0xF9400762u, // ldr x2, [x27, #8]
                             0x8B020020u, // add x0, x1, x2
                             0xA97FFBFDu, // ldp x29, x30, [sp, #-8]
                             0xD282021Bu, // mov x27, #0x1010
                             0x8B3B63FFu, // add sp, sp, x27
                             Ret};
  Code[8] |= static_cast<uint32_t>((Plt - (Text + 8 * 4)) / 4);
  const BinaryImage Image = makeImage({{Text, Code}, {Plt, pltEntry(Plt, Got)}},
                                      {{Text, "big_frame"}}, {"fixture_fill"});
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    auto Result = run(Image, Context, {Text}, LLVM);
    ASSERT_TRUE(Result.Success) << Result.Error;
    std::string Source;
    llvm::raw_string_ostream Output(Source);
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    Options.Image = &Image;
    ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, Options,
                                           nullptr, &Image)
                     : HighCEmitter().emit(Result.HighFuncs, Output, Options));
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    // The import is undescribed: HighC declares it without a prototype,
    // LLVM C as variadic.
    const std::string Fill =
        std::string(LLVM ? "uint64_t fixture_fill(uint64_t address, ...)"
                         : "int64_t fixture_fill(uintptr_t address)") +
        R"C( {
  uint64_t *words = (uint64_t *)address;
  words[0] = 22;
  words[512] += 1;
  return 0;
}
)C";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Source + Fill + R"C(
int main(void) {
  return big_frame(20) != 43 || big_frame(UINT64_C(0xFFFFFFFFFFFFFFF0)) != 7;
}
)C",
          {Level, "-fsanitize=address,undefined", "-fno-sanitize-recover=all"});
  }
}

TEST(AAPCS64CallContract, TheFramePointerAFunctionOnlyStoresIsItsCallersFrame) {
  // keep_frame(buf) stores the x29 it was entered with, as Go's mcall and
  // morestack keep it in the goroutine's gobuf.  The register is no
  // parameter, and one register is no context save: it is the caller's
  // frame, which C reads with __builtin_frame_address(1).
  const BinaryImage Image = makeImage({{Text,
                                        {0xF900001Du, // str x29, [x0]
                                         Ret}}},
                                      {{Text, "keep_frame"}}, {});
  const std::string Source = highC(Image, {Text});
  EXPECT_NE(Source.find("__builtin_frame_address(1)"), std::string::npos)
      << Source;
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  source_call_execution_test::compileAndRun(Source + R"C(
int main(void) {
  uint64_t kept = 0;
  /* A real call: inlined, the function would have no caller of its own. */
  __typeof__(keep_frame) *volatile call = keep_frame;
  call((void *)&kept);
  return kept != (uintptr_t)__builtin_frame_address(0);
}
)C",
                                            {}, /*NeedsCallerFrame=*/true);
}

TEST(AAPCS64CallContract, AContextSaveReadsTheVectorRegistersItStores) {
  // save_all(buf) stores x9 to x12, four caller-saved registers that are
  // no parameters: a context save, as Go's asyncPreempt keeps the
  // registers of the code it interrupts.  The vector registers stored
  // with them are part of that context: q16 is read whole and d17 as its
  // bits.  Alone, a stored vector register is a spill and stays unknown.
  const BinaryImage Image = makeImage({{Text,
                                        {0xA9002809u, // stp x9, x10, [x0]
                                         0xA901300Bu, // stp x11, x12, [x0, #16]
                                         0x3D800810u, // str q16, [x0, #32]
                                         0xFD001811u, // str d17, [x0, #48]
                                         Ret}}},
                                      {{Text, "save_all"}}, {});
  const std::string Source = highC(Image, {Text});
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  for (const char *Read : {"mov %0, x9", "mov %0.16b, v16.16b", "d17"})
    EXPECT_NE(Source.find(Read), std::string::npos) << Read << "\n" << Source;

  const BinaryImage Spill = makeImage({{Text,
                                        {0x3D800810u, // str q16, [x0, #32]
                                         Ret}}},
                                      {{Text, "spill"}}, {});
  const std::string Alone = highC(Spill, {Text});
  EXPECT_EQ(Alone.find("v16.16b"), std::string::npos) << Alone;
  EXPECT_NE(Alone.find("__builtin_trap"), std::string::npos) << Alone;
}

TEST(AAPCS64CallContract, AContextSaveStoresVectorRegistersWithWriteback) {
  // Go's arm64 asyncPreempt keeps v0 to v31 four at a time, with ST1 and a
  // post-index: each register it writes to memory is stored, as a plain
  // store's value is, and read from the machine.
  //   save_all: stp x9, x10, [x0]; stp x11, x12, [x0, #16]
  //             add x1, x0, #32
  //             st1 {v16.16b, v17.16b, v18.16b, v19.16b}, [x1], #64; ret
  const BinaryImage Image =
      makeImage({{Text,
                  {0xA9002809u, // stp x9, x10, [x0]
                   0xA901300Bu, // stp x11, x12, [x0, #16]
                   0x91008001u, // add x1, x0, #32
                   0x4C9F2030u, // st1 {v16-v19}, [x1], #64
                   Ret}}},
                {{Text, "save_all"}}, {});
  const std::string Source = highC(Image, {Text});
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  for (const char *Read : {"v16.16b", "v17.16b", "v18.16b", "v19.16b"})
    EXPECT_NE(Source.find(Read), std::string::npos) << Read << "\n" << Source;
}

TEST(AArch64RegisterViews, ALoadedByteReachesAReadOfTheLowByteAfterAJoin) {
  // One path loads a byte into w7 and the other sets x7 whole; after the
  // join the code extracts x7's low byte.  The load writes w7 as the
  // zero-extension of a temporary.  The pass that projects a block's last
  // wide write onto the narrower views other blocks read took every
  // zero-extension for one of the register's own slice and skipped it, so
  // the byte view kept the 100 an earlier `mov w7, #100` gave it: the
  // function returned 100 for whatever byte it loaded.
  //   pick: mov w7, #100; cbz x1, 1f; ldrb w7, [x0]; b 2f
  //   1:    orr x7, xzr, #0x30
  //   2:    ubfx x0, x7, #0, #8; ret
  const BinaryImage Image = makeImage({{Text,
                                        {0x52800C87u, // mov w7, #100
                                         0xB4000061u, // cbz x1, 1f
                                         0x39400007u, // ldrb w7, [x0]
                                         0x14000002u, // b 2f
                                         0xB27C07E7u, // orr x7, xzr, #0x30
                                         0xD3401CE0u, // ubfx x0, x7, #0, #8
                                         Ret}}},
                                      {{Text, "pick"}}, {});
  const std::string Source = highC(Image, {Text});
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  source_call_execution_test::compileAndRun(Source + R"C(
int main(void) {
  unsigned char byte = 0x41;
  return pick(&byte, 1) == 0x41 && pick(&byte, 0) == 0x30 ? 0 : 1;
}
)C");
}

TEST(AAPCS64CallContract,
     ADarwinThreadLocalCallKeepsTheRegistersItsThunkKeeps) {
  // current_id(_, bias) returns *ID + bias for a thread-local variable ID:
  // `mov x9, x1; adrp x0, desc; add x0, x0, desc; ldr x8, [x0]; blr x8;
  // ldr x0, [x0]; add x0, x0, x9; ret`.  The descriptor's thunk, which dyld
  // points at tlv_get_addr, returns the variable's address and keeps X9.
  // reuse_id(flag, bias) computes the descriptor into X8 before a branch, as
  // rustc does: one path calls the thunk with it and adds *ID to the bias,
  // and after the join the function calls the thunk with X8 again, which
  // holds the descriptor there only because the first call keeps it.
  // Mixed overwrites X8 on that path instead, so the second call reads an
  // unknown descriptor.
  constexpr va_t Vars = 0x20C18;
  constexpr va_t Reuse = Text + 0x40;
  constexpr va_t Clear = Text + 0x80;
  enum class Kind { ThreadLocal, Regular, Mixed, StaleTarget };
  const auto Decompile = [&](Kind K) {
    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::MachO;
    Segment TextSeg = codeSegment("__TEXT", Text, 0x100);
    if (K == Kind::StaleTarget)
      // The word loaded is X8's until a call writes X8; the call through X8
      // after it, with the descriptor set again, calls something else.
      place(TextSeg, Text,
            {0xAA0103E9u, // mov x9, x1
             adrp(0, Text + 4, Vars), addX(0, 0, Vars), ldrX(8, 0, 0),
             0x9400001Cu, // bl clear
             adrp(0, Text + 0x14, Vars), addX(0, 0, Vars), blr(8),
             ldrX(0, 0, 0),
             0x8B090000u, // add x0, x0, x9
             Ret});
    else
      place(TextSeg, Text,
            {0xAA0103E9u, // mov x9, x1
             adrp(0, Text + 4, Vars), addX(0, 0, Vars), ldrX(8, 0, 0), blr(8),
             ldrX(0, 0, 0),
             0x8B090000u, // add x0, x0, x9
             Ret});
    place(TextSeg, Clear, {0xD2800008u /* mov x8, #0 */, Ret});
    place(TextSeg, Reuse,
          {0xAA0103E9u, // mov x9, x1
           adrp(8, Reuse + 4, Vars), addX(8, 8, Vars),
           0xB40000C0u, // cbz x0, join
           ldrX(10, 8, 0),
           0xAA0803E0u, // mov x0, x8
           blr(10), ldrX(11, 0, 0),
           K == Kind::Mixed ? 0xAA0103E8u  // mov x8, x1
                            : 0x8B0B0129u, // add x9, x9, x11
           ldrX(10, 8, 0),                 // join:
           0xAA0803E0u,                    // mov x0, x8
           blr(10), ldrX(0, 0, 0),
           0x8B090000u, // add x0, x0, x9
           Ret});
    Img.Segments.push_back(std::move(TextSeg));
    Segment Data;
    Data.Name = "__DATA";
    Data.VA = Vars;
    Data.Size = Data.FileSz = 24;
    Data.Data.assign(24, 0);
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Img.Segments.push_back(std::move(Data));
    Section Thread;
    Thread.Name = "__thread_vars";
    Thread.SegmentName = "__DATA";
    Thread.VA = Vars;
    Thread.Size = 24;
    Thread.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Thread.Type = K == Kind::Regular ? llvm::MachO::S_REGULAR
                                     : llvm::MachO::S_THREAD_LOCAL_VARIABLES;
    Img.Sections.push_back(std::move(Thread));
    // Where the descriptor lies in a regular section, the image's
    // thread-local variables are elsewhere.
    if (K == Kind::Regular) {
      Section Elsewhere;
      Elsewhere.Name = "__thread_vars";
      Elsewhere.SegmentName = "__DATA";
      Elsewhere.VA = Vars + 0x100;
      Elsewhere.Size = 24;
      Elsewhere.Type = llvm::MachO::S_THREAD_LOCAL_VARIABLES;
      Img.Sections.push_back(std::move(Elsewhere));
    }
    EXPECT_TRUE(Img.recordDyldBindSlot(Vars, "__tlv_bootstrap", 0,
                                       "/usr/lib/libSystem.B.dylib", false));
    for (const auto &[Entry, Name] :
         {std::pair<va_t, const char *>{Text, "_current_id"},
          {Reuse, "_reuse_id"},
          {Clear, "_clear"}}) {
      Symbol Function = Symbol::makeFunc(Entry, Entry == Clear ? 8 : 0x3C);
      Function.Name = Name;
      Img.Symbols.push_back(std::move(Function));
    }
    return highC(Img, {Text, Reuse, Clear});
  };
  const auto Reads = [](const std::string &Body) {
    size_t Count = 0;
    for (size_t At = Body.find("neverd_tlv_address("); At != std::string::npos;
         At = Body.find("neverd_tlv_address(", At + 1))
      ++Count;
    return Count;
  };
  const std::string Kept = Decompile(Kind::ThreadLocal);
  const std::string KeptBody = body(Kept, "current_id");
  ASSERT_FALSE(KeptBody.empty()) << Kept;
  EXPECT_EQ(Reads(KeptBody), 1u) << Kept;
  EXPECT_EQ(KeptBody.find("__builtin_trap"), std::string::npos) << Kept;
  const std::string ReuseBody = body(Kept, "reuse_id");
  ASSERT_FALSE(ReuseBody.empty()) << Kept;
  EXPECT_EQ(Reads(ReuseBody), 2u) << Kept;
  EXPECT_EQ(ReuseBody.find("__builtin_trap"), std::string::npos) << Kept;
  const std::string Mixed = Decompile(Kind::Mixed);
  ASSERT_FALSE(body(Mixed, "reuse_id").empty()) << Mixed;
  EXPECT_EQ(Reads(body(Mixed, "reuse_id")), 1u) << Mixed;
  const std::string Regular = Decompile(Kind::Regular);
  ASSERT_FALSE(body(Regular, "current_id").empty()) << Regular;
  EXPECT_EQ(Regular.find("neverd_tlv_address"), std::string::npos) << Regular;
  const std::string Stale = Decompile(Kind::StaleTarget);
  ASSERT_FALSE(body(Stale, "current_id").empty()) << Stale;
  EXPECT_EQ(Reads(body(Stale, "current_id")), 0u) << Stale;
}

/// An AArch64 ELF image of the routines \p Code places at their addresses
/// from Text, each named as its symbol table states with the size it states.
BinaryImage
outlinedImage(const std::vector<std::tuple<va_t, const char *, uint64_t,
                                           std::vector<uint32_t>>> &Code) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Segment TextSeg = codeSegment(".text", Text, 0x400);
  for (const auto &[At, Name, Size, Words] : Code) {
    place(TextSeg, At, Words);
    Symbol Function = Symbol::makeFunc(At, Size);
    Function.Name = Name;
    Function.Origin = NameOrigin::Stated;
    Img.Symbols.push_back(std::move(Function));
  }
  Img.Segments.push_back(std::move(TextSeg));
  return Img;
}

uint32_t bl(va_t At, va_t Target) {
  return 0x94000000u | (static_cast<uint32_t>((Target - At) >> 2) & 0x3FFFFFF);
}
uint32_t b(va_t At, va_t Target) {
  return 0x14000000u | (static_cast<uint32_t>((Target - At) >> 2) & 0x3FFFFFF);
}

TEST(AAPCS64CallContract, AMachineOutlinedRoutineRunsInItsCallersPlace) {
  // LLVM's machine outliner moves a sequence several functions repeat into
  // OUTLINED_FUNCTION_<n> and calls it with BL from where it ran; the
  // routine keeps no convention.  The first reads its caller's stack slot
  // into x20 and leaves the flags its caller tests; the second passes the
  // caller's x19 on to the call it ends in, `b callee`; the third calls
  // through a pointer it loads from the caller's x19, `br x8`.  Each call
  // stands for its routine's body, so no flag or register reads garbage and
  // no call names a routine.  A routine named otherwise, one that branches,
  // one that writes x30 and one that moves the stack pointer stay calls.
  constexpr va_t UseFlags = Text, UseThunk = Text + 0x40;
  constexpr va_t UseIndirect = Text + 0x80, UseBranchy = Text + 0xC0;
  constexpr va_t UseNamed = Text + 0x100, UseLink = Text + 0x140;
  constexpr va_t UseStack = Text + 0x180, Callee = Text + 0x200;
  constexpr va_t Flags = Text + 0x220, Thunk = Text + 0x240;
  constexpr va_t Indirect = Text + 0x260, Branchy = Text + 0x280;
  constexpr va_t Helper = Text + 0x2A0, Link = Text + 0x2C0;
  constexpr va_t Stack = Text + 0x2E0;
  constexpr uint32_t SaveFrame = 0xA9BE7BFDu;      // stp x29, x30, [sp, #-32]!
  constexpr uint32_t RestoreFrame = 0xA8C27BFDu;   // ldp x29, x30, [sp], #32
  constexpr uint32_t SaveX19 = 0xF9000BF3u;        // str x19, [sp, #16]
  constexpr uint32_t RestoreX19 = 0xF9400BF3u;     // ldr x19, [sp, #16]
  constexpr uint32_t SaveX20 = 0xF9000BF4u;        // str x20, [sp, #16]
  constexpr uint32_t RestoreX20 = 0xF9400BF4u;     // ldr x20, [sp, #16]
  constexpr uint32_t KeepX0 = 0xF9000FE0u;         // str x0, [sp, #24]
  constexpr uint32_t X19FromX0 = 0xAA0003F3u;      // mov x19, x0
  constexpr uint32_t X0FromX19 = 0xAA1303E0u;      // mov x0, x19
  constexpr uint32_t ReadKept = 0xF9400FF4u;       // ldr x20, [sp, #24]
  constexpr uint32_t CompareAllOnes = 0xB100069Fu; // cmn x20, #1
  constexpr uint32_t SetIfEqual = 0x1A9F17E0u;     // cset w0, eq
  constexpr uint32_t AddW20 = 0x0B140000u;         // add w0, w0, w20
  // A caller that keeps x0 in its frame for the routine at \p Target.
  const auto FlagsCaller = [&](va_t At, va_t Target) {
    return std::vector<uint32_t>{
        SaveFrame,  SaveX20, SetFrame,   KeepX0,       bl(At + 16, Target),
        SetIfEqual, AddW20,  RestoreX20, RestoreFrame, Ret};
  };
  // A caller that holds x0 in x19 for the routine at \p Target.
  const auto X19Caller = [&](va_t At, va_t Target) {
    return std::vector<uint32_t>{
        SaveFrame, SaveX19,    SetFrame,     X19FromX0, bl(At + 16, Target),
        AddW0One,  RestoreX19, RestoreFrame, Ret};
  };
  const BinaryImage Img = outlinedImage({
      {UseFlags, "use_flags", 40, FlagsCaller(UseFlags, Flags)},
      {UseThunk, "use_thunk", 36, X19Caller(UseThunk, Thunk)},
      {UseIndirect, "use_indirect", 36, X19Caller(UseIndirect, Indirect)},
      {UseBranchy, "use_branchy", 36, X19Caller(UseBranchy, Branchy)},
      {UseNamed, "use_named", 40, FlagsCaller(UseNamed, Helper)},
      {UseLink, "use_link", 36, X19Caller(UseLink, Link)},
      {UseStack, "use_stack", 36, X19Caller(UseStack, Stack)},
      {Callee, "callee", 8, {0x8B010000u /* add x0, x0, x1 */, Ret}},
      {Flags, "OUTLINED_FUNCTION_0", 12, {ReadKept, CompareAllOnes, Ret}},
      {Thunk,
       "OUTLINED_FUNCTION_1",
       12,
       {X0FromX19, 0x528000A1u /* mov w1, #5 */, b(Thunk + 8, Callee)}},
      {Indirect,
       "OUTLINED_FUNCTION_2",
       12,
       {0xF9400268u /* ldr x8, [x19] */, X0FromX19, br(8)}},
      // No size: Mach-O states none, so the branch alone refuses it.
      {Branchy,
       "OUTLINED_FUNCTION_3",
       0,
       {0xB4000040u /* cbz x0, +8 */, 0xD2800020u /* mov x0, #1 */, Ret}},
      {Helper, "stack_leaf", 12, {ReadKept, CompareAllOnes, Ret}},
      {Link,
       "OUTLINED_FUNCTION_4",
       8,
       {0xAA1303FEu /* mov x30, x19 */, b(Link + 4, Callee)}},
      {Stack,
       "OUTLINED_FUNCTION_5",
       12,
       {0xD10043FFu /* sub sp, sp, #16 */, 0x910043FFu /* add sp, sp, #16 */,
        Ret}},
  });
  const std::string Source =
      highC(Img, {UseFlags, UseThunk, UseIndirect, UseBranchy, UseNamed,
                  UseLink, UseStack, Callee, Branchy, Helper, Link, Stack});
  for (const char *Name : {"use_flags", "use_thunk", "use_indirect"}) {
    const std::string Body = body(Source, Name);
    ASSERT_FALSE(Body.empty()) << Name << "\n" << Source;
    EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Name << "\n"
                                                              << Source;
    EXPECT_EQ(Body.find("OUTLINED_FUNCTION"), std::string::npos) << Name << "\n"
                                                                 << Source;
  }
  EXPECT_NE(body(Source, "use_thunk").find("callee("), std::string::npos)
      << Source;
  for (const auto &[Name, Kept] :
       {std::pair{"use_branchy", "OUTLINED_FUNCTION_3("},
        std::pair{"use_named", "stack_leaf("},
        std::pair{"use_link", "OUTLINED_FUNCTION_4("},
        std::pair{"use_stack", "OUTLINED_FUNCTION_5("}}) {
    const std::string Body = body(Source, Name);
    ASSERT_FALSE(Body.empty()) << Name << "\n" << Source;
    EXPECT_NE(Body.find(Kept), std::string::npos) << Name << "\n" << Source;
  }
}

TEST(AAPCS64CallContract, ARoutineEveryCallLiftsIsNoFunctionOfItsOwn) {
  // A machine-outlined routine each call lifts in its caller's place is
  // part of its callers: the whole image takes it for no function, whose
  // own body would read a stack slot its callers alone set.  One a call
  // keeps, as it branches, or a tail jump names, stays a function, and so
  // does one a run asks for.
  constexpr va_t UseFlags = Text, UseBranchy = Text + 0x40;
  constexpr va_t TailUser = Text + 0x80, Flags = Text + 0x100;
  constexpr va_t Branchy = Text + 0x120, Tail = Text + 0x140;
  constexpr uint32_t SaveFrame = 0xA9BE7BFDu;    // stp x29, x30, [sp, #-32]!
  constexpr uint32_t RestoreFrame = 0xA8C27BFDu; // ldp x29, x30, [sp], #32
  constexpr uint32_t KeepX0 = 0xF9000FE0u;       // str x0, [sp, #24]
  constexpr uint32_t ReadKept = 0xF9400FE0u;     // ldr x0, [sp, #24]
  const auto Caller = [&](va_t At, va_t Target) {
    return std::vector<uint32_t>{
        SaveFrame, SetFrame,     KeepX0, bl(At + 12, Target),
        AddW0One,  RestoreFrame, Ret};
  };
  const BinaryImage Img = outlinedImage({
      {UseFlags, "use_kept", 28, Caller(UseFlags, Flags)},
      {UseBranchy, "use_branchy", 28, Caller(UseBranchy, Branchy)},
      {TailUser, "tail_user", 4, {b(TailUser, Tail)}},
      {Flags, "OUTLINED_FUNCTION_0", 8, {ReadKept, Ret}},
      // No size: the branch alone keeps its call.
      {Branchy,
       "OUTLINED_FUNCTION_3",
       0,
       {0xB4000040u /* cbz x0, +8 */, 0xD2800020u /* mov x0, #1 */, Ret}},
      {Tail, "OUTLINED_FUNCTION_6", 8, {ReadKept, Ret}},
  });
  for (const bool Whole : {true, false}) {
    SCOPED_TRACE(Whole);
    llvm::LLVMContext Context;
    const PipelineResult Result =
        run(Img, Context,
            Whole ? std::set<va_t>{}
                  : std::set<va_t>{UseFlags, UseBranchy, TailUser, Flags,
                                   Branchy, Tail});
    ASSERT_TRUE(Result.Success) << Result.Error;
    const auto Lifted = [&](va_t Entry) {
      return llvm::any_of(Result.LowFuncs, [&](const LowFunc &Function) {
        return Function.Entry == Entry;
      });
    };
    EXPECT_TRUE(Lifted(UseFlags));
    EXPECT_EQ(Lifted(Flags), !Whole);
    EXPECT_TRUE(Lifted(Branchy));
    EXPECT_TRUE(Lifted(Tail));
    if (!Whole)
      continue;
    const auto Audit = llvm::find_if(
        Result.FunctionAudits,
        [&](const PipelineFunctionAudit &A) { return A.Entry == Flags; });
    ASSERT_NE(Audit, Result.FunctionAudits.end());
    EXPECT_EQ(Audit->Disposition,
              PipelineFunctionDisposition::AbsorbedFunctionChunk);
  }
  const std::string Source = highC(Img, {});
  EXPECT_EQ(Source.find("OUTLINED_FUNCTION_0("), std::string::npos) << Source;
  const std::string Kept = body(Source, "use_kept");
  ASSERT_FALSE(Kept.empty()) << Source;
  EXPECT_EQ(Kept.find("__builtin_trap"), std::string::npos) << Source;
  EXPECT_NE(Source.find("OUTLINED_FUNCTION_3("), std::string::npos) << Source;
  EXPECT_NE(Source.find("OUTLINED_FUNCTION_6("), std::string::npos) << Source;
}

TEST(AAPCS64CallContract, AWindowsWordPairSurvivesARetryLoop) {
  // The Rust cleanup forwarder updates a counter in a retry loop between
  // the call returning a boxed trait object and the return of X0 and X1.
  // A second predecessor at the retry block cannot prove either field.
  constexpr va_t Forward = Text + 0x40, Source = Text + 0x80;
  for (bool Pair : {true, false}) {
    SCOPED_TRACE(Pair);
    const auto Image = makeImage(
        {{Text,
          {PushFrame, SetFrame, bl(Text + 8, Forward),
           0xCA010000 /* eor x0, x0, x1 */, PopFrame, Ret}},
         {Forward,
          {PushFrame, SetFrame, bl(Forward + 8, Source),
           0x52800068 /* mov w8, #3 */, 0x71000508 /* subs w8, w8, #1 */,
           0x54FFFFE1 /* b.ne .-4 */, PopFrame, Ret}},
         {Source,
          {Pair ? 0xD37DF001u /* lsl x1, x0, #3 */ : 0xD503201Fu,
           0x91001C00u /* add x0, x0, #7 */, Ret}}},
        {{Text, "consumer"}, {Forward, "forward_pair"}, {Source, "producer"}},
        {}, false, BinaryFormat::COFF);
    llvm::LLVMContext Context;
    const auto Result = run(Image, Context, {Text});
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    bool Found = false;
    for (const auto &Block : Result.MedFuncs.front().Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst() &&
            Op.Inputs[0].ConstVal == Forward) {
          Found = true;
          EXPECT_EQ(Op.Output.Kind == MedVar::Temp && Op.Output.Size == 16,
                    Pair);
        }
    ASSERT_TRUE(Found);
    if (Pair) {
      const auto C = highC(Image, {Text});
      EXPECT_NE(C.find("unsigned __int128 forward_pair("), std::string::npos)
          << C;
      EXPECT_EQ(C.find("__builtin_trap"), std::string::npos) << C;
      EXPECT_EQ(C.find("swiftcall"), std::string::npos) << C;
    }
  }
}

TEST(AAPCS64CallContract, ARecordItsCallReturnedIsProvenOnceThatCallIs) {
  // pair_source() returns what an import gives in x0 and that plus 2 in x1;
  // forward_pair() keeps both words of its call of it in x20 and x21 across
  // another import's call and returns them, as a Rust function returns the
  // slice its allocator's call gave.  Its x1 is a field only once its call
  // of pair_source() returns the record, which a proof of pair_source()
  // brings, so use_pair(), which adds both words forward_pair() returns,
  // reads no garbage.
  constexpr va_t Source = Text, Forward = Text + 0x20, Use = Text + 0x60;
  const BinaryImage Img = makeImage(
      {{Source,
        {PushFrame, SetFrame, bl(Source + 8, Plt),
         0x91000801 /* add x1, x0, #2 */, PopFrame, Ret}},
       {Forward,
        {0xA9BE7BFD /* stp x29, x30, [sp, #-32]! */,
         0xF9000BF5 /* str x21, [sp, #16] */,
         0xF9000FF4 /* str x20, [sp, #24] */, SetFrame,
         bl(Forward + 0x10, Source), 0xAA0103F5 /* mov x21, x1 */,
         0xAA0003F4 /* mov x20, x0 */, bl(Forward + 0x1C, Plt + 0x10),
         0xAA1403E0 /* mov x0, x20 */, 0xAA1503E1 /* mov x1, x21 */,
         0xF9400FF4 /* ldr x20, [sp, #24] */,
         0xF9400BF5 /* ldr x21, [sp, #16] */,
         0xA8C27BFD /* ldp x29, x30, [sp], #32 */, Ret}},
       {Use,
        {PushFrame, SetFrame, bl(Use + 8, Forward),
         0x8B010000 /* add x0, x0, x1 */, PopFrame, Ret}},
       {Plt, pltEntry(Plt, Got)},
       {Plt + 0x10, pltEntry(Plt + 0x10, Got + 8)}},
      {{Source, "pair_source"}, {Forward, "forward_pair"}, {Use, "use_pair"}},
      {"neverd_test_source", "neverd_test_sink"});
  const std::string Output = highC(Img, {Source, Forward, Use});
  const std::string Body = body(Output, "use_pair");
  ASSERT_FALSE(Body.empty()) << Output;
  EXPECT_NE(Body.find("forward_pair("), std::string::npos) << Output;
  EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Output;
}

TEST(AAPCS64CallContract, AMachOVariadicImportCanNameItsExecutableStub) {
  BinaryImage Img = makeImage({{Plt, pltEntry(Plt, Got)}}, {}, {"_open"},
                              /*Defined=*/false, BinaryFormat::MachO);
  // __stubs records the executable address as the import's native address.
  Img.Imports.front().IATAddr = Plt;
  Img.recordImportStub(Plt, 0);
  Img.Imports.push_back({"libSystem", "_fcntl", 0, Got});
  EXPECT_EQ(c_stub::variadicImportOfStub(Img, Plt), "open");
  ASSERT_NE(Img.findImportAt(Got), nullptr);
  EXPECT_TRUE(c_stub::variadicImportOfStub(Img, Got).empty());
}

TEST(AAPCS64CallContract, AJumpToAVariadicImportsStubIsThatStub) {
  // Go's darwin libc trampolines are one jump to the stub of the routine
  // they stand for, `syscall.libc_fcntl_trampoline: B _fcntl`, and pass it
  // every argument, the one variadic argument fcntl reads too. The
  // trampoline is fcntl's stub: HighC's definition passes that argument on
  // (its unit called fcntl() with no argument), LLVM C lifts no stub, and
  // the caller calls fcntl with the argument it sets, in the stack word
  // Darwin passes a variadic argument in and in X2 elsewhere. A function
  // that takes the trampoline's address, as Go's syscall wrappers do, finds
  // it declared as the stub is defined. A jump to a routine with fixed
  // parameters stays a function of its own.
  constexpr va_t Trampoline = Text, Closer = Text + 0x10, Caller = Text + 0x40,
                 Taker = Text + 0x80;
  constexpr va_t CloseStub = Plt + 0x10;
  const auto Adr = [](unsigned Rd, va_t At, va_t Target) {
    const int64_t Delta =
        static_cast<int64_t>(Target) - static_cast<int64_t>(At);
    return 0x10000000u | (static_cast<uint32_t>(Delta & 3) << 29) |
           ((static_cast<uint32_t>(Delta >> 2) & 0x7FFFF) << 5) | Rd;
  };
  for (BinaryFormat Format : {BinaryFormat::ELF, BinaryFormat::MachO}) {
    SCOPED_TRACE(static_cast<int>(Format));
    const bool Darwin = Format == BinaryFormat::MachO;
    std::vector<uint32_t> Code = {0xD10083FF, // sub sp, sp, #32
                                  0xA9017BFD, // stp x29, x30, [sp, #16]
                                  0x910043FD, // add x29, sp, #16
                                  0x52800060, // mov w0, #3
                                  0x52800081, // mov w1, #4
                                  0xD2810002, // mov x2, #0x800
                                  0xF90003E2, // str x2, [sp]
                                  bl(Caller + 0x1C, Trampoline),
                                  0xA9417BFD,  // ldp x29, x30, [sp, #16]
                                  0x910083FF,  // add sp, sp, #32
                                  0xD65F03C0}; // ret
    const BinaryImage Img =
        makeImage({{Trampoline, {b(Trampoline, Plt)}},
                   {Closer, {b(Closer, CloseStub)}},
                   {Caller, Code},
                   {Taker, {Adr(0, Taker, Trampoline), 0xD65F03C0}}, // ret
                   {Plt, pltEntry(Plt, Got)},
                   {CloseStub, pltEntry(CloseStub, Got + 8)}},
                  {{Trampoline, "fcntl_trampoline"},
                   {Closer, "close_trampoline"},
                   {Caller, "caller"},
                   {Taker, "trampoline_address"}},
                  {Darwin ? "_fcntl" : "fcntl", Darwin ? "_close" : "close"},
                  /*Defined=*/false, Format);
    const Import *Paired = Img.findImportStubAt(Trampoline);
    ASSERT_NE(Paired, nullptr);
    EXPECT_EQ(Paired->Name, Darwin ? "_fcntl" : "fcntl");
    EXPECT_EQ(Img.findImportStubAt(Closer), nullptr);
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      std::set<va_t> Selected{Closer, Caller, Taker};
      if (!LLVM)
        Selected.insert(Trampoline);
      auto Result = run(Img, Context, Selected, LLVM);
      ASSERT_TRUE(Result.Success) << Result.Error;
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      CEmitterOptions Options;
      Options.TheArch = Img.Arch;
      Options.Format = Img.Format;
      Options.Image = &Img;
      ASSERT_TRUE(LLVM
                      ? LLVMCEmitter().emit(*Result.LlvmModule, Output, Options,
                                            nullptr, &Img)
                      : HighCEmitter().emit(Result.HighFuncs, Output, Options));
      // A definition, not the declaration LLVM C prints first.
      const auto Definition = [&](const std::string &Name) {
        for (size_t At = Source.find(" " + Name + "("); At != std::string::npos;
             At = Source.find(" " + Name + "(", At + 1)) {
          const size_t End = Source.find('\n', At);
          if (End != std::string::npos && Source[End - 1] == '{')
            return Source.substr(At, Source.find("\n}", End) - At);
        }
        return std::string();
      };
      if (!LLVM) {
        const std::string Stub = Definition("fcntl_trampoline");
        ASSERT_FALSE(Stub.empty()) << Source;
        if (Darwin) {
          EXPECT_NE(Stub.find("__asm__(\"b _fcntl\")"), std::string::npos)
              << Stub;
          EXPECT_EQ(Stub.find("va_arg"), std::string::npos) << Stub;
        } else {
          EXPECT_NE(Stub.find("va_arg(arguments, void *)"), std::string::npos)
              << Stub;
          EXPECT_NE(Stub.find("fcntl(arg0, arg1, argument2)"),
                    std::string::npos)
              << Stub;
        }
        // Declared before the body that takes its address as it is defined.
        EXPECT_NE(Source.find("int fcntl_trampoline(int arg0, int arg1, ...);"),
                  std::string::npos)
            << Source;
        EXPECT_EQ(Source.find(" fcntl_trampoline(void)"), std::string::npos)
            << Source;
      }
      const std::string Calls = Definition("caller");
      ASSERT_FALSE(Calls.empty()) << Source;
      EXPECT_TRUE(llvm::Regex("fcntl\\([^,]*3[^,]*, [^,]*4[^,]*, [^;]*0x800")
                      .match(Calls))
          << Calls;
      EXPECT_TRUE(llvm::Regex("close\\(arg_?[0-9]\\)")
                      .match(Definition("close_trampoline")))
          << Source;
    }
  }
}

} // namespace
